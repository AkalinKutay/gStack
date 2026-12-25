// The threads together, with the loopback radio: a gNB with an L1 and a ran-slot of the test on one
// end of the channel, a UE on the other one.

#include "gnb/front_end/front_end.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "common/buffer/pool.h"
#include "radio/api/air_time.h"
#include "radio/loopback/channel_hub.h"
#include "tests/gnb/front_end/front_end_test_util.h"
#include "tests/radio/loopback/signals.h"

namespace gstack::gnb {
namespace {

using Mode = SlotClock::Mode;
using radio::ChannelHub;
using radio::Fault;
using radio::FaultType;
using radio::RxStatus;
using radio::TxStatus;

FrontEndConfig stepped_config() {
  FrontEndConfig config;
  config.radio = radio_config();
  config.time = Mode::stepped;
  config.tdd = kDddsu;
  return config;
}

// Another signal in every slot; the first sample is never zero.
std::vector<cs16> signal_of(int64_t slot, uint64_t direction) {
  std::vector<cs16> samples =
      radio::white_samples(kSlot, 8000, static_cast<uint64_t>(slot + 7) * 2 + direction);
  samples.at(0) = {1, 1};
  return samples;
}

// Disturbs the threads, each in its own way, so that they meet in ever new orders.
class Jitter {
 public:
  explicit Jitter(uint32_t seed) : state_(seed) {}
  void pause() {
    if (state_ == 0) return;
    state_ = state_ * 1'103'515'245 + 12'345;
    const uint32_t draw = state_ >> 16;
    if (draw % 4 == 0) std::this_thread::sleep_for(std::chrono::microseconds(draw % 700));
  }

 private:
  uint32_t state_;
};

// What a run left behind. Every thread writes its own members.
struct Log {
  // ran-slot
  std::vector<int64_t> ticks, missed;
  // L1
  std::vector<std::pair<SampleTime, int64_t>> steps;  // clock, dl_due
  std::vector<std::pair<int64_t, uint32_t>> chunks;   // slot, lost samples
  std::vector<int64_t> wrong_ul;                      // slots that are not what the UE sent
  // The UE: DL slots that were complete, and those that were not
  std::vector<int64_t> heard, damaged;

  RadioStatus status;
  uint64_t slot_lost_tx = 0, dl_slot_missed = 0;
  friend bool operator==(const Log&, const Log&) = default;
};

// L1 as phy.md 6.5 describes the stepped one: a DL slot of the cell carries signal_of(slot, 0) in
// its DL symbols, and what the UL slots bring is compared with what the UE sent.
class SteppedL1 final : public phy::L1 {
 public:
  SteppedL1(Log& log, const CellTiming& timing, Jitter jitter)
      : log_(log), timing_(timing), jitter_(jitter) {}

  Result<void> open(const phy::L1Ports& ports) override {
    ports_.emplace(ports);
    return {};
  }
  void close() noexcept override {}
  Notifier& dl_notifier() noexcept override { return dl_; }
  Notifier& ul_notifier() noexcept override { return ul_; }
  uint32_t dl_budget_us() const noexcept override { return 220; }

  void step(SlotPoint dl_due) noexcept override {
    jitter_.pause();
    const int64_t due = slot_index(dl_due);
    log_.steps.emplace_back(ports_->clock.sample_now(), due);
    EXPECT_EQ(due, last_due_.exchange(due) + 1);
    phy::DlSlotRequest request{};
    while (ports_->phy_dl.try_pop(request)) {
      EXPECT_EQ(slot_index(request.dl_tti.slot), due);
    }
    if (ports_->running && timing_.plan(due).dl_symbols != 0) send(due);
    phy::PhyControlRequest control{};
    while (ports_->phy_ctl.try_pop(control)) {
      ports_->running = control.type == phy::PhyControlRequest::Type::Start;
      phy::PhyIndication done{};
      done.type = phy::PhyIndication::Type::Control;
      EXPECT_TRUE(ports_->ind_dl.try_push(done));
    }
    size_t ul_slots = 0;
    for (const phy::RxChunk& chunk : pop_all(ports_->rx_chunk)) {
      const int64_t slot = slot_index(chunk.slot);
      EXPECT_EQ(chunk.first_sample, 0U);  // whole slots only
      EXPECT_EQ(chunk.count, kSlot);
      log_.chunks.emplace_back(slot, chunk.lost);
      if (chunk.lost == 0 && !is_from_ue(slot)) log_.wrong_ul.push_back(slot);
      ++ul_slots;
    }
    EXPECT_LE(ul_slots, 4U);
  }

  // Until the step with this dl_due has begun.
  void wait_for_step(int64_t due) const {
    while (last_due_ < due) std::this_thread::sleep_for(std::chrono::microseconds(100));
  }

 private:
  void send(int64_t slot) {
    const std::vector<cs16> signal = signal_of(slot, 0);
    const auto to = ports_->tx_samples.subspan(static_cast<size_t>(slot % 20 * kSlot), kSlot);
    const int64_t end = timing_.plan(slot).dl_symbols == 0x3FFF ? kSlot : 8232;
    std::copy_n(signal.begin(), end, to.begin());
    EXPECT_TRUE(
        ports_->tx_slot.try_push({slot_point(slot), slot * kSlot, timing_.plan(slot).dl_symbols}));
    ports_->radio_tx.notify();
  }
  // The window of the slot begins 300 samples early, and the UE sends all the time.
  bool is_from_ue(int64_t slot) const {
    const std::vector<cs16> before = signal_of(slot - 1, 1), own = signal_of(slot, 1);
    const auto samples = ports_->rx_samples.subspan(static_cast<size_t>(slot % 20 * kSlot), kSlot);
    return std::equal(samples.begin(), samples.begin() + 300, before.end() - 300) &&
           std::equal(samples.begin() + 300, samples.end(), own.begin());
  }

  Log& log_;
  const CellTiming& timing_;
  Jitter jitter_;
  std::optional<phy::L1Ports> ports_;
  Notifier dl_, ul_;
  std::atomic<int64_t> last_due_{3};  // the first tick is that of slot 1
};

// The loop of ran-slot around IPhyPort::wait(), as src/gnb/threads will have it.
class RanSlot {
 public:
  RanSlot(Log& log, L1Link& link, Jitter jitter) : log_(log), link_(link), jitter_(jitter) {}
  ~RanSlot() { join(); }

  int64_t stop_at = kNoSlot;  // the cell is stopped with this tick

  void run() {
    thread_ = std::thread([this] {
      while (link_.step_gate.wait_turn()) take_turn();
    });
  }
  void join() {
    link_.step_gate.close();
    if (thread_.joinable()) thread_.join();
  }

 private:
  void take_turn() {
    jitter_.pause();
    pop_all(link_.ind_dl);
    pop_all(link_.ind_ul);
    pop_all(link_.ind_rx);
    for (const phy::PhyIndication& indication : pop_all(link_.ind_tx)) {
      log_.missed.push_back(slot_index(indication.slot));
    }
    for (const phy::PhyIndication& tick : pop_all(link_.ind_slot)) {
      const int64_t slot = slot_index(tick.slot);
      log_.ticks.push_back(slot);
      phy::DlSlotRequest request{};
      request.dl_tti.slot = tick.slot_tick.target;
      EXPECT_TRUE(link_.phy_dl.try_push(request));
      if (slot == stop_at) {
        control(phy::PhyControlRequest::Type::Stop);
        // Then the ticks go on until all answers to the Stop are taken, and no further.
        turns_until_start_ = kTicksWithoutDevice + 1;
      }
    }
    if (!link_.running && --turns_until_start_ == 0) {
      control(phy::PhyControlRequest::Type::Start);
    }
  }
  void control(phy::PhyControlRequest::Type type) {
    phy::PhyControlRequest request{};
    request.type = type;
    EXPECT_TRUE(link_.phy_ctl.try_push(request));
  }

  static constexpr int kTicksWithoutDevice = 8;

  Log& log_;
  L1Link& link_;
  Jitter jitter_;
  int turns_until_start_ = 1;  // turns without a cell; the first one of every stream
  std::thread thread_;
};

struct Pools {
  static constexpr uint32_t kBytes = 1024, kBlocks = 2;
  AlignedVector<std::byte> dl = AlignedVector<std::byte>(
                               BufferPool::required_bytes(kBytes, kBlocks)),
                           ul = dl;
  std::unique_ptr<BufferPool> tb_dl = BufferPool::create("tb_dl", kBytes, kBlocks, dl).value(),
                              tb_ul = BufferPool::create("tb_ul", kBytes, kBlocks, ul).value();
};

struct Setup {
  std::vector<Fault> faults;
  int64_t slots = 60;         // that the UE sends
  int64_t stop_at = kNoSlot;  // see RanSlot; then the radio is started again
  uint32_t jitter = 0;
};

// A gNB of the pattern DDDSU against a UE that sends in all slots and listens.
Log run_cell(const Setup& setup) {
  Log log;
  const CellTiming timing = timing_for(kDddsu);
  const std::shared_ptr<ChannelHub> hub = ChannelHub::create(2, kRate, 1).value();
  hub->set_link(0, 1, {});
  hub->set_link(1, 0, {});
  hub->expect_restart(0);
  for (const Fault& fault : setup.faults) hub->add_fault(0, fault);

  SlotClock clock(Mode::stepped, kRate, kSlot, 0);
  radio::RadioEnv env;
  env.time = Mode::stepped;
  env.hub = hub;
  CheckedRadio radio(radio::make_radio("loopback", env).value());
  env.hub_endpoint = 1;
  const std::unique_ptr<radio::Radio> ue_radio = radio::make_radio("loopback", env).value();
  const rt::ThreadPlan plan = test_plan();
  const std::unique_ptr<L1Link> link = L1Link::create(kSlot, plan).value();
  const std::unique_ptr<FrontEnd> front_end =
      FrontEnd::create(stepped_config(), plan, radio, clock, *link).value();
  const Result<radio::RadioCaps> caps = front_end->open();
  EXPECT_TRUE(caps) << caps.error().message;
  EXPECT_FALSE(caps.value().realtime);
  const CounterDelta slot_lost_tx(metrics::counter("slot_lost_tx")),
      dl_slot_missed(metrics::counter("dl_slot_missed"));

  Pools pools;
  SteppedL1 l1(log, timing, Jitter(setup.jitter));
  EXPECT_TRUE(l1.open(link->ports(*pools.tb_dl, *pools.tb_ul, clock)));
  RanSlot ran_slot(log, *link, Jitter(setup.jitter * 3));
  ran_slot.stop_at = setup.stop_at;
  ran_slot.run();

  EXPECT_TRUE(ue_radio->open(radio_config()));
  EXPECT_TRUE(ue_radio->start(0));
  std::thread ue([&] {
    Jitter jitter(setup.jitter * 7);
    std::vector<cs16> heard(kSlot);
    for (int64_t slot = 0; slot < setup.slots; ++slot) {
      jitter.pause();
      const std::vector<cs16> own = signal_of(slot, 1);
      EXPECT_EQ(ue_radio->transmit({slot * kSlot, own, {{{0, kSlot}, {}}}, 1, true}), TxStatus::ok);
      EXPECT_EQ(ue_radio->receive(heard, 0).status, RxStatus::ok);
      if (heard == std::vector<cs16>(kSlot)) continue;
      std::vector<cs16> sent = signal_of(slot, 0);
      const uint16_t dl = timing.plan(slot).dl_symbols;
      std::fill(sent.begin() + (dl == 0x3FFF ? kSlot : dl == 0 ? 0 : 8232), sent.end(), cs16{});
      (heard == sent ? log.heard : log.damaged).push_back(slot);
    }
  });

  const Result<void> started = front_end->start(l1);
  EXPECT_TRUE(started) << started.error().message;
  if (setup.stop_at != kNoSlot) {
    RadioStatus status;
    while (status.state != RadioState::restart) status = front_end->wait_status(status, 60'000);
    EXPECT_EQ(status.cause, RestartCause::device_error);
    while (link->running) std::this_thread::sleep_for(std::chrono::microseconds(100));
    const Result<void> restarted = front_end->restart();
    EXPECT_TRUE(restarted) << restarted.error().message;
  }
  ue.join();
  // Nobody sends any more, so radio-rx waits for the packet across the end of the last slot.
  l1.wait_for_step(setup.slots + 3);
  front_end->stop();
  ran_slot.join();
  for (const phy::PhyIndication& indication : pop_all(link->ind_tx)) {
    log.missed.push_back(slot_index(indication.slot));
  }
  log.status = front_end->status();
  log.slot_lost_tx = slot_lost_tx();
  log.dl_slot_missed = dl_slot_missed();
  EXPECT_EQ(radio.leads.without_lead.load(), 0);
  return log;
}

std::vector<int64_t> range(int64_t from, int64_t to) {
  std::vector<int64_t> all;
  for (int64_t i = from; i <= to; ++i) all.push_back(i);
  return all;
}
std::vector<int64_t> dl_slots(int64_t from, int64_t to) {
  std::vector<int64_t> slots = range(from, to);
  std::erase_if(slots, [](int64_t slot) { return slot % 5 == 4; });
  return slots;
}
template <class T>
std::vector<T> operator+(std::vector<T> a, const std::vector<T>& b) {
  a.insert(a.end(), b.begin(), b.end());
  return a;
}
// The UL slots from the first one on, all complete but for the given ones.
std::vector<std::pair<int64_t, uint32_t>> ul_slots(
    int64_t to, const std::vector<std::pair<int64_t, uint32_t>>& lost) {
  std::vector<std::pair<int64_t, uint32_t>> slots;
  for (int64_t slot = 3; slot <= to; ++slot) {
    if (slot % 5 < 3) continue;
    const auto found = std::find_if(lost.begin(), lost.end(),
                                    [&](const auto& entry) { return entry.first == slot; });
    slots.emplace_back(slot, found == lost.end() ? 0 : found->second);
  }
  return slots;
}

// The Start of the cell goes to L1 with tick 1, whose step ends with slot 4. So the first tick for
// ran-slot is the second one, and the first slot on air is its target, 5.
TEST(FrontEndStepped, StartsWithoutLockingUp) {
  const Log log = run_cell({});
  EXPECT_EQ(log.ticks, range(2, 60));
  EXPECT_EQ(log.heard, dl_slots(5, 59));
  EXPECT_EQ(log.damaged, std::vector<int64_t>());
  EXPECT_EQ(log.missed, std::vector<int64_t>());
  EXPECT_EQ(log.chunks, ul_slots(59, {}));
  EXPECT_EQ(log.wrong_ul, std::vector<int64_t>());
  std::vector<std::pair<SampleTime, int64_t>> steps;
  for (int64_t tick = 1; tick <= 60; ++tick) steps.emplace_back(tick * kSlot - 300, tick + 3);
  EXPECT_EQ(log.steps, steps);
  EXPECT_EQ(log.status, RadioStatus{});
  EXPECT_EQ(log.slot_lost_tx + log.dl_slot_missed, 0U);
}

TEST(FrontEndStepped, FaultsCostTheirSlotsAndNoTicks) {
  const std::vector<Fault> faults = {
      {FaultType::rx_gap, 8 * kSlot - 300 + kPacket, 2 * kPacket},  // two packets of slot 8
      {FaultType::rx_delay, 12 * kSlot, 1, 2'200'000},
      {FaultType::rx_overflow, 21 * kSlot + 100, 30'000},  // up to the start of slot 24
      {FaultType::tx_late, 31 * kSlot},
      {FaultType::tx_time_error, 36 * kSlot + kPacket},         // one packet
      {FaultType::tx_sequence_error, 41 * kSlot + 2 * kPacket}  // and the next one
  };
  const Log log = run_cell({.faults = faults});
  EXPECT_EQ(log.ticks, range(2, 60));
  EXPECT_EQ(log.heard, dl_slots(5, 30) + dl_slots(32, 35) + dl_slots(37, 40) + dl_slots(42, 59));
  EXPECT_EQ(log.damaged, (std::vector<int64_t>{36, 41}));
  EXPECT_EQ(log.missed, (std::vector<int64_t>{31}));
  EXPECT_EQ(log.chunks, ul_slots(59, {{8, 2 * kPacket}, {23, kSlot}}));
  EXPECT_EQ(log.wrong_ul, std::vector<int64_t>());
  EXPECT_EQ(log.status, (RadioStatus{RadioState::degraded, RestartCause::none}));
  EXPECT_EQ(log.slot_lost_tx, 3U);
  EXPECT_EQ(log.dl_slot_missed, 0U);  // L1 was in time

  for (const uint32_t jitter : {1U, 2U, 3U, 4U, 5U}) {
    EXPECT_EQ(run_cell({.faults = faults, .jitter = jitter}), log) << jitter;
  }
}

// L1::step() may get 4 slots with UL symbols (phy.md 6.5; the L1 of the test checks it), also when
// late samples come all at once. A packet at the start of slot n ends at 0.5 n + 0.070 ms. With
// tick k L1 stops waiting for slot k - 10, and tick k needs no samples until 0.5 k + 0.25 ms.
TEST(FrontEndStepped, LateSamplesDoNotOverloadAStep) {
  using Lost = std::vector<std::pair<int64_t, uint32_t>>;
  struct Case {
    int64_t slot;
    uint32_t delay_us;
    Lost lost;
  };
  const std::vector<Case> cases = {
      // The last tick without samples is 18 (9.25 ms) or 19 (9.75 ms).
      {8, 5250, {{8, kSlot}}},
      {8, 5500, {{8, kSlot}}},
      {8, 5750, {{8, kSlot}, {9, kSlot}}},
      {8, 6000, {{8, kSlot}, {9, kSlot}}},
      // Tick 23 (11.75 ms) or 24 (12.25 ms)
      {13, 5250, {{13, kSlot}}},
      {13, 5500, {{13, kSlot}}},
      {13, 5750, {{13, kSlot}, {14, kSlot}}},
      {13, 6000, {{13, kSlot}, {14, kSlot}}},
  };
  for (const Case& c : cases) {
    SCOPED_TRACE(testing::Message() << "slot " << c.slot << ", " << c.delay_us << " us");
    const Log log = run_cell(
        {.faults = {{FaultType::rx_delay, c.slot * kSlot, 1, c.delay_us * 1000}}, .slots = 40});
    EXPECT_EQ(log.ticks, range(2, 40));
    EXPECT_EQ(log.chunks, ul_slots(39, c.lost));
    EXPECT_EQ(log.wrong_ul, std::vector<int64_t>());
  }
}

// The same when the samples never come: the overflow begins with slot n and the stream goes on m
// slots later.
TEST(FrontEndStepped, OverflowDoesNotOverloadAStep) {
  const std::vector<std::pair<int64_t, int64_t>> cases = {{8, 10}, {8, 11},  {9, 10},
                                                          {9, 14}, {13, 10}, {13, 11}};
  for (const auto& [slot, length] : cases) {
    SCOPED_TRACE(testing::Message() << "slot " << slot << ", " << length << " slots");
    const Log log = run_cell({.faults = {{FaultType::rx_overflow, slot * kSlot - 300,
                                          static_cast<uint32_t>(length * kSlot)}},
                              .slots = 40});
    EXPECT_EQ(log.ticks, range(2, 40));
    std::vector<std::pair<int64_t, uint32_t>> lost;
    for (int64_t n = slot; n < slot + length; ++n) {
      if (n % 5 >= 3) lost.emplace_back(n, kSlot);
    }
    EXPECT_EQ(log.chunks, ul_slots(39, lost));
  }
}

// radio-tx opens a burst with a lead of zeros in the slot before; the samples are not zero here to
// make it visible. The radio puts nothing in front of it, and it stays one burst.
TEST(FrontEndStepped, RadioAddsNoSecondLead) {
  const std::shared_ptr<ChannelHub> hub = ChannelHub::create(1, kRate, 1).value();
  hub->set_link(0, 0, {});
  radio::RadioEnv env;
  env.time = Mode::stepped;
  env.hub = hub;
  const std::unique_ptr<radio::Radio> radio = radio::make_radio("loopback", env).value();
  ASSERT_TRUE(radio->open(radio_config()));
  ASSERT_TRUE(radio->start(0));
  const std::vector<cs16> samples(kSlot, cs16{5, 5});
  EXPECT_EQ(radio->transmit({0, samples, {{{11'290, 11'520}, {}}}, 1, true}), TxStatus::ok);
  EXPECT_EQ(radio->transmit({kSlot, samples, {{{0, 8462}, {}}}, 1, false}), TxStatus::ok);
  std::vector<cs16> heard(2 * kSlot);
  ASSERT_EQ(radio->receive(heard, 0).status, RxStatus::ok);
  std::vector<cs16> expected(2 * kSlot);
  std::fill(expected.begin() + 11'290, expected.begin() + 11'520 + 8462, cs16{5, 5});
  EXPECT_EQ(heard, expected);
  radio::RadioEvent event{};
  ASSERT_TRUE(radio->wait_event(event, 0));
  EXPECT_EQ(event.type, radio::RadioEventType::burst_ack);
  EXPECT_EQ(event.time, 11'520 + 8462);
  EXPECT_FALSE(radio->wait_event(event, 0));
}

// transmit() fails with slot 30. The cell is stopped with tick 35, whose step still brings slot 38.
// 8 ticks later, with slot 43, the stream begins again, and as at the first start the cell follows
// 4 slots after it.
TEST(FrontEndStepped, RestartContinuesTheTimeAxis) {
  // In the second case radio-rx cannot find the error itself: it waits for samples that radio-tx
  // did not get rid of.
  for (const int64_t offset : {7, 5000}) {
    const std::vector<Fault> faults = {{FaultType::device_error, 30 * kSlot + offset}};
    const Log log = run_cell({.faults = faults, .slots = 70, .stop_at = 35});
    EXPECT_EQ(log.ticks, range(2, 35) + range(45, 70));
    EXPECT_EQ(log.heard, dl_slots(5, 29) + dl_slots(48, 69));
    EXPECT_EQ(log.damaged, std::vector<int64_t>());
    EXPECT_EQ(log.missed, dl_slots(30, 37));  // with the step of slot 38 the cell is gone
    EXPECT_EQ(log.chunks, ul_slots(69, {{33, kSlot}, {34, kSlot}, {38, kSlot}, {39, kSlot}}));
    EXPECT_EQ(log.wrong_ul, std::vector<int64_t>());
    EXPECT_EQ(log.status, RadioStatus{});
    for (const uint32_t jitter : {1U, 2U, 3U}) {
      EXPECT_EQ(run_cell({.faults = faults, .slots = 70, .stop_at = 35, .jitter = jitter}), log)
          << offset << ", " << jitter;
    }
  }
}

// --- Set-up -------------------------------------------------------------------------------------

struct Parts {
  std::shared_ptr<ChannelHub> hub = ChannelHub::create(1, kRate, 1).value();
  SlotClock clock{Mode::stepped, kRate, kSlot, 0};
  std::unique_ptr<radio::Radio> radio = [this] {
    radio::RadioEnv env;
    env.time = Mode::stepped;
    env.hub = hub;
    return radio::make_radio("loopback", env).value();
  }();
  rt::ThreadPlan plan = test_plan();
  std::unique_ptr<L1Link> link = L1Link::create(kSlot, plan).value();
  SilentL1 l1;

  Result<std::unique_ptr<FrontEnd>> create(const FrontEndConfig& config) {
    return FrontEnd::create(config, plan, *radio, clock, *link);
  }
};

TEST(FrontEndSetUp, ThirdFailureWithinAMinuteIsTheLast) {
  Parts parts;
  parts.hub->expect_restart(0);
  // The first stream is over with slot 2; at any later start the device does not answer.
  parts.hub->add_fault(0, {FaultType::device_error, 2 * kSlot + 7, 1'000'000'000});
  const std::unique_ptr<FrontEnd> front_end = parts.create(stepped_config()).value();
  EXPECT_FALSE(front_end->restart());        // never started
  EXPECT_FALSE(front_end->start(parts.l1));  // not open
  ASSERT_TRUE(front_end->open());
  parts.link->step_gate.close();  // there is no ran-slot
  ASSERT_TRUE(front_end->start(parts.l1));
  EXPECT_FALSE(front_end->start(parts.l1));
  RadioStatus status;
  while (status.state != RadioState::restart) status = front_end->wait_status(status, 60'000);
  EXPECT_EQ(front_end->status(), status);
  EXPECT_EQ(front_end->wait_status(status, 1), status);

  parts.link->running = true;
  const Result<void> refused = front_end->restart();
  ASSERT_FALSE(refused);
  EXPECT_EQ(refused.error().code, Errc::invalid_state);
  parts.link->running = false;
  for (int attempt = 1; attempt <= 3; ++attempt) {
    EXPECT_FALSE(front_end->is_exhausted()) << attempt;
    const Result<void> failed = front_end->restart();
    ASSERT_FALSE(failed);
    EXPECT_EQ(failed.error().code, Errc::io_error);
  }
  EXPECT_TRUE(front_end->is_exhausted());
}

TEST(FrontEndSetUp, FailuresFurtherApartAreForgiven) {
  Parts parts;
  parts.hub->expect_restart(0);
  parts.hub->add_fault(0, {FaultType::device_error, 2 * kSlot + 7, 4'000'000'000});
  const std::unique_ptr<FrontEnd> front_end = parts.create(stepped_config()).value();
  ASSERT_TRUE(front_end->open());
  parts.link->step_gate.close();
  ASSERT_TRUE(front_end->start(parts.l1));
  RadioStatus status;
  while (status.state != RadioState::restart) status = front_end->wait_status(status, 60'000);
  for (int attempt = 0; attempt < 5; ++attempt) {
    EXPECT_FALSE(front_end->restart());
    EXPECT_FALSE(front_end->is_exhausted()) << attempt;
    parts.clock.observe(parts.clock.sample_now() + 30 * int64_t{kRate});  // 30 s
  }
  EXPECT_FALSE(front_end->restart());
  EXPECT_FALSE(front_end->restart());
  EXPECT_TRUE(front_end->is_exhausted());
}

TEST(FrontEndSetUp, StopsWhileEverybodyWaits) {
  Parts parts;
  parts.hub = nullptr;
  // The other endpoint never starts, so nothing moves.
  const std::shared_ptr<ChannelHub> hub = ChannelHub::create(2, kRate, 1).value();
  radio::RadioEnv env;
  env.time = Mode::stepped;
  env.hub = hub;
  parts.radio = radio::make_radio("loopback", env).value();
  const std::unique_ptr<FrontEnd> front_end = parts.create(stepped_config()).value();
  ASSERT_TRUE(front_end->open());
  ASSERT_TRUE(front_end->start(parts.l1));
  std::this_thread::sleep_for(std::chrono::milliseconds(5));
  front_end->stop();
  front_end->stop();
  EXPECT_EQ(front_end->status(), RadioStatus{});
}

TEST(FrontEndSetUp, RejectsWhatDoesNotFit) {
  Parts parts;
  const auto problem = [&](auto change) {
    FrontEndConfig config = stepped_config();
    change(config);
    const Result<std::unique_ptr<FrontEnd>> made = parts.create(config);
    if (!made) return made.error().message;
    const Result<radio::RadioCaps> caps = made.value()->open();
    return caps ? std::string() : caps.error().message;
  };
  EXPECT_EQ(problem([](FrontEndConfig&) {}), "");
  EXPECT_NE(problem([](FrontEndConfig& c) { c.radio.sample_rate_hz += 0.5; }), "");
  EXPECT_NE(problem([](FrontEndConfig& c) { c.dl_lead_slots = 10; }), "");
  EXPECT_NE(problem([](FrontEndConfig& c) { c.tdd.period_slots = 3; }), "");
  EXPECT_NE(problem([](FrontEndConfig& c) { c.time = Mode::realtime; }), "");  // stepped radio
  EXPECT_NE(problem([](FrontEndConfig& c) {
              c.radio.sample_rate_hz = 46'080'000;
              c.radio.slot_samples = 23'040;
              c.radio.tx_lead_samples = 460;
            }),
            "");  // sample rings of 20 MHz
  EXPECT_NE(problem([](FrontEndConfig& c) { c.radio.samples_per_packet = 1921; }), "");
  parts.plan.fallback.reset();
  EXPECT_NE(problem([](FrontEndConfig&) {}), "");
  EXPECT_FALSE(L1Link::create(kSlot, parts.plan));
}

TEST(FrontEndSetUp, SampleRingsAreForL1) {
  Parts parts;
  Pools pools;
  const phy::L1Ports ports = parts.link->ports(*pools.tb_dl, *pools.tb_ul, parts.clock);
  EXPECT_EQ(ports.rx_samples.size(), static_cast<size_t>(20 * kSlot));
  EXPECT_EQ(ports.tx_samples.size(), static_cast<size_t>(20 * kSlot));
  EXPECT_EQ(parts.link->rx_samples(43).data(), ports.rx_samples.data() + 3 * kSlot);
  EXPECT_EQ(parts.link->tx_samples(-1).data(), ports.tx_samples.data() + 19 * kSlot);
  EXPECT_EQ(parts.link->tx_samples(19).size(), static_cast<size_t>(kSlot));
}

// A radio in realtime mode without samples. Its stream begins when start() returns.
class ClockProbe final : public radio::Radio {
 public:
  explicit ClockProbe(const SlotClock& clock) : clock_(clock) {}

  Result<radio::RadioCaps> open(const radio::RadioConfig&) override {
    return radio::RadioCaps{.actual_sample_rate_hz = kRate,
                            .actual_master_clock_hz = 0,
                            .rx_packet_samples = kPacket,
                            .realtime = true};
  }
  Result<void> start(SampleTime) override {
    begin_ns_ = radio::monotonic_ns();
    return {};
  }
  void stop() noexcept override {}
  radio::RxResult receive(std::span<cs16>, int64_t deadline_ns) noexcept override {
    check();
    sleep_until(deadline_ns);
    return {RxStatus::timeout, 0, 0};
  }
  TxStatus transmit(const radio::TxChunk& chunk) noexcept override {
    check();
    // Without a cell too: a slot that was sent as silence is no longer there for the cell, or for
    // the lead of its first burst.
    const int64_t slot = chunk.time / kSlot;
    if (clock_.now_ns() < clock_.slot_start_ns(slot) - 250'000) ++early;
    return TxStatus::ok;
  }
  bool wait_event(radio::RadioEvent&, uint32_t) noexcept override {
    sleep_until(radio::monotonic_ns() + 1'000'000);
    return false;
  }

  std::atomic<int> calls{0}, wrong{0}, early{0};

 private:
  static void sleep_until(int64_t mono_ns) {
    std::this_thread::sleep_for(std::chrono::nanoseconds(mono_ns - radio::monotonic_ns()));
  }
  // The first packet had ended when start() returned; whatever was sent after it is newer.
  void check() {
    const SampleTime shown = clock_.sample_now();
    const int64_t since_begin = radio::monotonic_ns() - begin_ns_;
    if (shown > -300 + kPacket + SampleRatio(kRate).to_samples(since_begin) + 1) ++wrong;
    ++calls;
  }

  const SlotClock& clock_;
  int64_t begin_ns_ = 0;
};

// The clock is much older than the time axis. If the threads saw it like that, all limits would be
// over: radio-rx would make ticks without data and radio-tx would send slots far in advance.
TEST(FrontEndSetUp, ClockKnowsTheTimeAxisBeforeTheThreadsStart) {
  SlotClock clock(Mode::realtime, kRate, kSlot, 0);
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  ClockProbe radio(clock);
  const rt::ThreadPlan plan = test_plan();
  const std::unique_ptr<L1Link> link = L1Link::create(kSlot, plan).value();
  FrontEndConfig config = stepped_config();
  config.time = Mode::realtime;
  const std::unique_ptr<FrontEnd> front_end =
      FrontEnd::create(config, plan, radio, clock, *link).value();
  ASSERT_TRUE(front_end->open());
  SilentL1 l1;
  ASSERT_TRUE(front_end->start(l1));
  while (radio.calls < 20) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  front_end->stop();
  EXPECT_EQ(radio.wrong.load(), 0);
  EXPECT_EQ(radio.early.load(), 0);  // slots before their cutoff
}

// Opens and starts every time, but its streams fail at once.
class FailingRadio final : public radio::Radio {
 public:
  explicit FailingRadio(RxStatus failure) : failure_(failure) {}

  Result<radio::RadioCaps> open(const radio::RadioConfig&) override {
    ++opened;
    return radio::RadioCaps{.actual_sample_rate_hz = kRate,
                            .actual_master_clock_hz = 0,
                            .rx_packet_samples = kPacket,
                            .realtime = false};
  }
  Result<void> start(SampleTime) override { return {}; }
  void stop() noexcept override {}
  radio::RxResult receive(std::span<cs16>, int64_t) noexcept override { return {failure_, 0, 0}; }
  TxStatus transmit(const radio::TxChunk&) noexcept override { return TxStatus::ok; }
  bool wait_event(radio::RadioEvent&, uint32_t) noexcept override { return false; }

  int opened = 0;

 private:
  RxStatus failure_;
};

struct FailingFrontEnd {
  explicit FailingFrontEnd(RxStatus failure) : radio(failure) {
    link->step_gate.close();  // there is no ran-slot
    EXPECT_TRUE(front_end->open());
    EXPECT_TRUE(front_end->start(l1));
  }
  // The present stream has failed.
  RadioStatus wait_for_failure() {
    RadioStatus status = front_end->status();
    while (status.state != RadioState::restart) status = front_end->wait_status(status, 60'000);
    return status;
  }
  // A stream that lasted for this long: the clock stands still while the threads do not run.
  void let_pass(int64_t seconds) {
    front_end->stop();
    clock.observe(clock.sample_now() + seconds * int64_t{kRate});
  }

  FailingRadio radio;
  SlotClock clock{Mode::stepped, kRate, kSlot, 0};
  std::unique_ptr<L1Link> link = L1Link::create(kSlot, test_plan()).value();
  SilentL1 l1;
  std::unique_ptr<FrontEnd> front_end =
      FrontEnd::create(stepped_config(), test_plan(), radio, clock, *link).value();
};

// platform.md 1.3. A restart helps only if its stream lasts: the first failure is that of the
// stream begun by the first restart().
TEST(FrontEndSetUp, StreamsThatFailAtOnceAreFailures) {
  FailingFrontEnd test(RxStatus::device_error);
  for (int restart = 1; restart <= 3; ++restart) {
    EXPECT_EQ(test.wait_for_failure().cause, RestartCause::device_error);
    EXPECT_TRUE(test.front_end->restart()) << restart;
    EXPECT_FALSE(test.front_end->is_exhausted()) << restart;
  }
  test.wait_for_failure();
  EXPECT_FALSE(test.front_end->restart());
  EXPECT_TRUE(test.front_end->is_exhausted());
  EXPECT_EQ(test.radio.opened, 4);
  EXPECT_FALSE(test.front_end->restart());  // for good
  EXPECT_EQ(test.radio.opened, 4);
}

TEST(FrontEndSetUp, StreamsThatLastFor60sAreNoFailures) {
  FailingFrontEnd test(RxStatus::device_error);
  for (int restart = 1; restart <= 10; ++restart) {
    test.wait_for_failure();
    test.let_pass(60);
    EXPECT_TRUE(test.front_end->restart()) << restart;
  }
  // 59 s are too short, but three such failures do not fall into 60 s.
  for (int restart = 1; restart <= 10; ++restart) {
    test.wait_for_failure();
    test.let_pass(59);
    EXPECT_TRUE(test.front_end->restart()) << restart;
  }
  EXPECT_FALSE(test.front_end->is_exhausted());
}

// A stream that lasted is not the first of three failures either.
TEST(FrontEndSetUp, CountingBeginsAfterAStreamThatLasted) {
  FailingFrontEnd test(RxStatus::device_error);
  test.wait_for_failure();
  ASSERT_TRUE(test.front_end->restart());
  test.wait_for_failure();
  test.let_pass(60);
  for (int restart = 1; restart <= 3; ++restart) {
    ASSERT_TRUE(test.front_end->restart()) << restart;
    test.wait_for_failure();
  }
  EXPECT_FALSE(test.front_end->restart());
  EXPECT_TRUE(test.front_end->is_exhausted());
}

TEST(FrontEndSetUp, EndOfTheStreamIsNotTriedAgain) {
  FailingFrontEnd test(RxStatus::stopped);
  EXPECT_EQ(test.wait_for_failure().cause, RestartCause::stream_ended);
  EXPECT_FALSE(test.front_end->is_exhausted());
  const Result<void> refused = test.front_end->restart();
  ASSERT_FALSE(refused);
  EXPECT_EQ(refused.error().code, Errc::invalid_state);
  EXPECT_TRUE(test.front_end->is_exhausted());
  EXPECT_EQ(test.radio.opened, 1);
}

// In realtime mode the time goes on while the device is opened.
class SlowRadio final : public radio::Radio {
 public:
  explicit SlowRadio(const SlotClock& clock) : clock_(clock) {}

  Result<radio::RadioCaps> open(const radio::RadioConfig&) override {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    opened_at_ = clock_.sample_now();
    return radio::RadioCaps{.actual_sample_rate_hz = kRate,
                            .actual_master_clock_hz = 0,
                            .rx_packet_samples = kPacket,
                            .realtime = true};
  }
  Result<void> start(SampleTime first_rx) override {
    leads.push_back(first_rx - opened_at_);
    return {};
  }
  void stop() noexcept override {}
  radio::RxResult receive(std::span<cs16>, int64_t) noexcept override {
    return {RxStatus::device_error, 0, 0};
  }
  TxStatus transmit(const radio::TxChunk&) noexcept override { return TxStatus::ok; }
  bool wait_event(radio::RadioEvent&, uint32_t) noexcept override { return false; }

  std::vector<SampleTime> leads;  // from open() to the first sample

 private:
  const SlotClock& clock_;
  SampleTime opened_at_ = 0;
};

TEST(FrontEndSetUp, RestartedStreamBeginsInTheFuture) {
  SlotClock clock(Mode::realtime, kRate, kSlot, 0);
  SlowRadio radio(clock);
  const rt::ThreadPlan plan = test_plan();
  const std::unique_ptr<L1Link> link = L1Link::create(kSlot, plan).value();
  FrontEndConfig config = stepped_config();
  config.time = Mode::realtime;
  const std::unique_ptr<FrontEnd> front_end =
      FrontEnd::create(config, plan, radio, clock, *link).value();
  ASSERT_TRUE(front_end->open());
  SilentL1 l1;
  ASSERT_TRUE(front_end->start(l1));
  while (front_end->status().state != RadioState::restart) {
    front_end->wait_status(front_end->status(), 60'000);
  }
  ASSERT_TRUE(front_end->restart());
  front_end->stop();
  ASSERT_EQ(radio.leads.size(), 2U);
  EXPECT_GT(radio.leads.back(), 0);
}

TEST(StepGate, GivesOneTurnAtATime) {
  StepGate gate;
  int turns = 0;  // no atomic: the gate has to order the accesses
  std::thread ran_slot([&] {
    while (gate.wait_turn()) ++turns;
  });
  for (int i = 1; i <= 2000; ++i) {
    gate.run_turn();
    ASSERT_EQ(turns, i);
  }
  gate.close();
  ran_slot.join();
  EXPECT_EQ(turns, 2000);
  gate.run_turn();  // returns at once
}

}  // namespace
}  // namespace gstack::gnb
