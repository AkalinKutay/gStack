#include "gnb/front_end/front_end.h"

#include <algorithm>
#include <atomic>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "common/log/log.h"
#include "radio/api/air_time.h"

namespace gstack::gnb {
namespace {

constexpr int64_t kFailureWindowNs = 60'000'000'000;

template <class Loop>
void run(void* loop, const std::atomic<bool>& stop) noexcept {
  while (static_cast<Loop*>(loop)->run_once(stop)) {
  }
}

}  // namespace

Result<std::unique_ptr<FrontEnd>> FrontEnd::create(const FrontEndConfig& config,
                                                   const rt::ThreadPlan& plan, radio::Radio& radio,
                                                   SlotClock& clock, L1Link& link) {
  const auto invalid = [](const std::string& reason) {
    return Error{Errc::invalid_argument, "radio front end: " + reason};
  };
  const radio::RadioConfig& rf = config.radio;
  if (!(rf.sample_rate_hz >= 1 && rf.sample_rate_hz <= 1e9) ||
      rf.sample_rate_hz != static_cast<uint32_t>(rf.sample_rate_hz)) {
    return invalid("the sample rate is not a whole number of Hz up to 1 GHz");
  }
  // L1 writes the samples of dl_lead_slots + 1 slots ahead of the one that is received.
  if (config.dl_lead_slots >= L1Link::kSampleRingSlots / 2) {
    return invalid("dl_lead_slots is " + std::to_string(config.dl_lead_slots));
  }
  const Result<CellTiming> timing =
      CellTiming::create({.sample_rate_hz = static_cast<uint32_t>(rf.sample_rate_hz),
                          .slot_samples = rf.slot_samples,
                          .n_ta_offset_tc = config.n_ta_offset_tc,
                          .tx_lead_samples = rf.tx_lead_samples,
                          .tx_tail_samples = rf.tx_tail_samples,
                          .tdd = config.tdd});
  if (!timing) return timing.error();
  if (link.rx_samples(0).size() != rf.slot_samples) {
    return invalid("the sample rings have another slot length");
  }

  std::unique_ptr<FrontEnd> self(new FrontEnd(config, timing.value(), radio, clock, link));
  const auto find = [&plan](const char* name, std::optional<rt::ThreadSpec>& spec) {
    if (const rt::ThreadSpec* const found = plan.find(name)) {
      spec = *found;
      spec->name = name;  // the fallback of realtime: off has another one
    }
    return spec.has_value();
  };
  if (!find("radio-rx", self->rx_spec_) || !find("radio-tx", self->tx_spec_) ||
      !find("radio-evt", self->evt_spec_)) {
    return Error{Errc::not_found, "the thread plan lacks radio-rx, radio-tx or radio-evt"};
  }
  return self;
}

FrontEnd::FrontEnd(const FrontEndConfig& config, const CellTiming& timing, radio::Radio& radio,
                   SlotClock& clock, L1Link& link)
    : config_(config), timing_(timing), radio_(radio), clock_(clock), link_(link) {}

FrontEnd::~FrontEnd() { stop(); }

Result<radio::RadioCaps> FrontEnd::open() {
  packet_samples_ = 0;
  Result<radio::RadioCaps> caps = radio_.open(config_.radio);
  if (!caps) return caps;
  const radio::RadioCaps& got = caps.value();
  const auto unsupported = [](const std::string& reason) {
    return Error{Errc::unsupported, "radio front end: the radio " + reason};
  };
  if (got.realtime == stepped()) return unsupported("runs in the other time mode");
  if (got.actual_sample_rate_hz != config_.radio.sample_rate_hz) {
    return unsupported("has a sample rate of " + std::to_string(got.actual_sample_rate_hz) + " Hz");
  }
  if (got.rx_packet_samples == 0 || timing_.slot_samples() % got.rx_packet_samples != 0) {
    return unsupported("receives packets of " + std::to_string(got.rx_packet_samples) + " samples");
  }
  packet_samples_ = got.rx_packet_samples;
  return caps;
}

Result<void> FrontEnd::start(phy::L1& l1) {
  if (packet_samples_ == 0 || rx_) {
    return Error{Errc::invalid_state, "radio front end: not open, or started before"};
  }
  const RadioEnvironment env{.radio = radio_,
                             .clock = clock_,
                             .timing = timing_,
                             .link = link_,
                             .l1 = l1,
                             .shared = shared_,
                             .metrics = metrics_,
                             .stepped = stepped(),
                             .packet_samples = packet_samples_,
                             .tick_to_target = config_.dl_lead_slots + 1,
                             .tx_cutoff_ns = int64_t{config_.tx_cutoff_us} * 1000};
  rx_.emplace(env);
  tx_.emplace(env);
  evt_.emplace(env);
  return start_at(0);
}

Result<void> FrontEnd::start_at(int64_t slot) {
  const SampleTime first = timing_.rx_start(slot);
  shared_.radio_stopped.store(false, std::memory_order_relaxed);
  if (Result<void> result = radio_.start(first); !result) {
    radio_.stop();  // the next attempt begins with open()
    return result;
  }
  started_ = true;
  // Until its first observe() the clock does not know the time axis of the radio: every limit would
  // be over at once, and radio-rx would make ticks before there is any data. start() returned after
  // the first packet, so this is what radio-rx would observe first; the next ones correct the
  // delay.
  clock_.observe(first + packet_samples_);

  shared_.first_target.store(kNoSlot, std::memory_order_relaxed);
  shared_.rx_failure.store(RestartCause::none, std::memory_order_relaxed);
  shared_.rx_failed_from.store(kNoSlot, std::memory_order_relaxed);
  shared_.tx_failed.store(false, std::memory_order_relaxed);
  shared_.rx_drained.store(false, std::memory_order_relaxed);
  // No tick targets the slots before that of the first tick, slot + 1, so nobody would ever deliver
  // them. Waiting for them would lock up stepped mode: radio-rx waits for these very slots.
  shared_.stepped_to.store(slot + 1 + config_.dl_lead_slots, std::memory_order_relaxed);
  for (std::atomic<int64_t>& from : shared_.cell_from) {
    from.store(kNoSlot, std::memory_order_relaxed);
  }
  shared_.tx_done.store(slot, std::memory_order_relaxed);
  rx_->start(slot);
  tx_->start(slot);

  Result<void> threads = start_threads();
  if (!threads) stop();
  return threads;
}

Result<void> FrontEnd::start_threads() {
  const auto start = [](const rt::ThreadSpec& spec, rt::Thread::Entry entry, void* loop,
                        std::optional<rt::Thread>& thread) -> Result<void> {
    Result<rt::Thread> started = rt::Thread::start(spec, entry, loop);
    if (!started) return started.error();
    thread.emplace(std::move(started).value());
    return {};
  };
  if (!stepped()) {
    if (Result<void> r = start(*evt_spec_, run<RadioEvt>, &*evt_, evt_thread_); !r) return r;
  }
  if (Result<void> r = start(*tx_spec_, run<RadioTx>, &*tx_, tx_thread_); !r) return r;
  return start(*rx_spec_, run<RadioRx>, &*rx_, rx_thread_);
}

void FrontEnd::stop() noexcept {
  if (!started_) return;
  for (std::optional<rt::Thread>* thread : {&rx_thread_, &tx_thread_, &evt_thread_}) {
    if (*thread) (*thread)->request_stop();
  }
  // A stepped receive() has no time limit; the others return within a slot, 100 ms at most.
  if (stepped()) shared_.stop_radio(radio_);
  shared_.rx_wake.notify();
  link_.radio_tx.notify();
  rx_thread_.reset();
  tx_thread_.reset();
  evt_thread_.reset();
  if (!stepped()) radio_.stop();
  started_ = false;
}

Result<void> FrontEnd::restart() {
  if (!rx_ || link_.running.load(std::memory_order_acquire)) {
    return Error{Errc::invalid_state, "radio front end: the cell is not stopped"};
  }
  wait_for_last_tick();
  stop();
  const RadioStatus ended = status();
  const std::optional<int64_t> begun = std::exchange(restarted_ns_, std::nullopt);
  if (ended.cause == RestartCause::stream_ended) {
    exhausted_ = true;
    return Error{Errc::invalid_state, "radio front end: the stream is at its end"};
  }
  // Otherwise a device that opens and fails at once would be started again for ever.
  if (ended.state == RadioState::restart && begun && clock_.now_ns() - *begun < kFailureWindowNs) {
    note_failure();
  }
  if (exhausted_) {
    return Error{Errc::io_error, "radio front end: the radio failed three times within 60 s"};
  }
  Result<void> result = reopen();
  if (result) {
    restarted_ns_ = clock_.now_ns();
  } else {
    GSTACK_LOG(gnb, error, "radio restart failed: {}", std::string_view(result.error().message));
    note_failure();
  }
  return result;
}

// Only if the device is given up: otherwise the ticks go on for ever.
void FrontEnd::wait_for_last_tick() noexcept {
  if (!stepped() || !started_ ||
      (!shared_.tx_failed.load(std::memory_order_acquire) &&
       shared_.rx_failure.load(std::memory_order_acquire) == RestartCause::none)) {
    return;
  }
  for (;;) {
    const uint32_t seen = shared_.status_changed.prepare();
    if (shared_.rx_drained.load(std::memory_order_acquire)) return;
    shared_.status_changed.wait(seen);
  }
}

Result<void> FrontEnd::reopen() {
  if (const Result<radio::RadioCaps> caps = open(); !caps) return caps.error();
  // Not before the present time: in realtime mode it went on. If the device needs longer than two
  // slots, it takes a later one and reports `restarted`.
  const SampleTime now = clock_.sample_now();
  const int64_t next =
      stepped() ? timing_.rx_slot(now - 1) + 1 : slot_count_at(now, timing_.slot_samples()) + 2;
  return start_at(std::max(rx_->resume_slot(), next));
}

void FrontEnd::note_failure() noexcept {
  const int64_t now = clock_.now_ns();
  if (failures_ns_[1] && now - *failures_ns_[1] < kFailureWindowNs) exhausted_ = true;
  failures_ns_[1] = failures_ns_[0];
  failures_ns_[0] = now;
}

RadioStatus FrontEnd::wait_status(RadioStatus seen, uint32_t timeout_ms) noexcept {
  const int64_t deadline = radio::monotonic_ns() + int64_t{timeout_ms} * 1'000'000;
  for (;;) {
    const uint32_t change = shared_.status_changed.prepare();
    const RadioStatus now = status();
    if (now != seen) {
      if (now.state == RadioState::running) {
        GSTACK_LOG(gnb, info, "radio state=running");
      } else {
        GSTACK_LOG(gnb, warn, "radio state={} cause={}", to_string(now.state),
                   to_string(now.cause));
      }
      return now;
    }
    if (!shared_.status_changed.wait_until(change, deadline)) return now;
  }
}

}  // namespace gstack::gnb
