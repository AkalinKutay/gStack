#include "radio/loopback/channel_hub.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "common/buffer/notifier.h"
#include "radio/api/call_gate.h"
#include "radio/loopback/fading.h"
#include "radio/loopback/kernels.h"

namespace gstack::radio {
namespace {

constexpr SampleTime kNever = std::numeric_limits<SampleTime>::min();
constexpr SampleTime kForever = std::numeric_limits<SampleTime>::max();
constexpr double kMaxTotalGain = 32;  // of all links to one endpoint; keeps BlockSum in range

// What a receiver may still read before the time it asks for: delays and the rest of a block.
constexpr int64_t kHistory = int64_t{kMaxLinkDelay} + kMaxTapDelay + kBlockSamples;
// seal() may touch the rest of the last block.
constexpr int64_t kSealed = kBlockSamples;
static_assert(ChannelHub::kMaxLead == SampleRing::kSamples - kHistory - kSealed);

constexpr SampleTime block_start(SampleTime t) noexcept {
  return t & ~static_cast<SampleTime>(kBlockSamples - 1);
}

// Waits for a change of another endpoint; false: this endpoint was stopped.
template <class Ready>
bool wait_for(Notifier& changed, const CallGate& gate, Ready ready) noexcept {
  for (;;) {
    const auto seen = changed.prepare();
    if (!gate.is_open()) return false;
    if (ready()) return true;
    changed.wait(seen);
  }
}

}  // namespace

struct ChannelHub::Endpoint {
  struct Inbound {
    uint32_t from;
    LinkPath path;
  };

  Endpoint(uint32_t endpoints, uint32_t own_index)
      : index(own_index), noise_power(endpoints, 0.0), delay_from(endpoints, 0) {}

  // Fixed before the streams start.
  const uint32_t index;
  std::vector<Inbound> links;        // to this endpoint
  std::vector<uint32_t> listeners;   // endpoints that hear this one
  std::vector<double> noise_power;   // by sender
  std::vector<uint32_t> delay_from;  // by sender; 0 without link
  NoiseSource noise;
  std::vector<Fault> faults;
  bool restartable = false;

  // Set-up thread; the sender reads first_sent.
  std::atomic<bool> attached{false};
  bool started = false;
  SampleTime first_sent = 0;

  SampleRing ring;

  alignas(kCacheLine) CallGate gate;                         // open while started
  std::atomic<bool> silent{false};                           // stopped, nobody waits for it
  alignas(kCacheLine) std::atomic<SampleTime> sent{kNever};  // everything before it is final
  std::atomic<SampleTime> reserved{kNever};                  // realtime: end of what is written now
  Notifier sent_changed;
  alignas(kCacheLine) std::atomic<SampleTime> received{kNever};  // stepped: not needed any more
  std::atomic<SampleTime> reading{kForever};  // realtime: oldest sample that is read now
  Notifier received_changed;
};

ChannelHub::ChannelHub(uint32_t endpoints, uint32_t sample_rate_hz, uint64_t seed,
                       SlotClock::Mode mode)
    : mode_(mode), sample_rate_hz_(sample_rate_hz), seed_(seed), air_(sample_rate_hz) {
  endpoints_.reserve(endpoints);
  for (uint32_t index = 0; index < endpoints; ++index) {
    endpoints_.push_back(std::make_unique<Endpoint>(endpoints, index));
  }
  // Built here, not in the first real-time call.
  sine_table();
  channel_kernels();
}

ChannelHub::~ChannelHub() = default;

Result<std::shared_ptr<ChannelHub>> ChannelHub::create(uint32_t endpoints, uint32_t sample_rate_hz,
                                                       uint64_t seed, SlotClock::Mode mode) {
  if (endpoints == 0 || endpoints > kMaxEndpoints) {
    return Error{Errc::invalid_argument, "channel hub: " + std::to_string(endpoints) +
                                             " endpoints; expected 1 to " +
                                             std::to_string(kMaxEndpoints)};
  }
  if (sample_rate_hz == 0) {
    return Error{Errc::invalid_argument, "channel hub: the sample rate is 0"};
  }
  return std::shared_ptr<ChannelHub>(new ChannelHub(endpoints, sample_rate_hz, seed, mode));
}

ChannelHub::Endpoint& ChannelHub::endpoint(uint32_t index) noexcept {
  GSTACK_ASSERT(index < endpoints_.size());
  return *endpoints_[index];
}

void ChannelHub::require_setup() const noexcept {
  GSTACK_ASSERT(!started_.load(std::memory_order_acquire) && "the channel is already in use");
}

void ChannelHub::set_link(uint32_t from, uint32_t to, const ChannelLink& link) noexcept {
  require_setup();
  Endpoint& sender = endpoint(from);
  Endpoint& receiver = endpoint(to);
  const auto reject = [&](const std::string& reason) {
    if (error_.empty()) {
      error_ = "channel link " + std::to_string(from) + " -> " + std::to_string(to) + ": " + reason;
    }
  };
  if (const std::optional<std::string> problem = LinkPath::check(link, sample_rate_hz_)) {
    return reject(*problem);
  }

  // Every random decision has a key of its own, whatever the other links are.
  enum : uint64_t { kErase, kFading, kNoise, kPurposes };
  const uint64_t pair = (uint64_t{from} * kMaxEndpoints + to) * kPurposes;
  std::unique_ptr<Fading> fading;
  if (link.tdl_profile != 0) {
#if GSTACK_RADIO_FADING
    Result<std::unique_ptr<Fading>> made = make_fading(
        link.tdl_profile, link.doppler_hz, sample_rate_hz_, splitmix64(seed_, pair + kFading));
    if (!made) return reject(made.error().message);
    fading = std::move(made).value();
#else
    return reject("tdl_profile " + std::to_string(link.tdl_profile) + " is not in this build");
#endif
  }
  LinkPath path(link, sample_rate_hz_, splitmix64(seed_, pair + kErase), std::move(fading));

  const auto same = std::find_if(receiver.links.begin(), receiver.links.end(),
                                 [&](const Endpoint::Inbound& in) { return in.from == from; });
  if (same != receiver.links.end()) {
    same->path = std::move(path);
  } else {
    receiver.links.push_back({from, std::move(path)});
    sender.listeners.push_back(to);
  }
  receiver.delay_from[from] = link.delay_samples;
  double gain = 0;
  for (const Endpoint::Inbound& in : receiver.links) gain += in.path.gain();
  if (gain > kMaxTotalGain) reject("the gains of all links to this endpoint add up to over 30 dB");

  // The noise of all links is one Gaussian process with the sum of their powers.
  receiver.noise_power[from] = std::pow(10.0, static_cast<double>(link.noise_dbfs) / 10);
  double power = 0;
  for (const double p : receiver.noise_power) power += p;
  if (power > NoiseSource::kMaxPower) reject("the noise of this endpoint is above 10 dBFS");
  receiver.noise = NoiseSource(
      power, splitmix64(seed_, uint64_t{to} * (kMaxEndpoints + 1) * kPurposes + kNoise));
}

void ChannelHub::add_fault(uint32_t index, const Fault& fault) noexcept {
  require_setup();
  endpoint(index).faults.push_back(fault);
}

void ChannelHub::expect_restart(uint32_t index) noexcept {
  require_setup();
  endpoint(index).restartable = true;
}

ChannelPort::ChannelPort(std::shared_ptr<ChannelHub> hub, uint32_t index) noexcept
    : hub_(std::move(hub)), index_(index) {}

Result<ChannelPort> ChannelPort::attach(std::shared_ptr<ChannelHub> hub, uint32_t endpoint) {
  if (hub == nullptr) return Error{Errc::invalid_argument, "channel hub: missing"};
  if (!hub->error_.empty()) return Error{Errc::invalid_argument, hub->error_};
  if (endpoint >= hub->endpoints_.size()) {
    return Error{Errc::invalid_argument, "channel hub: no endpoint " + std::to_string(endpoint)};
  }
  if (hub->endpoint(endpoint).attached.exchange(true, std::memory_order_acq_rel)) {
    return Error{Errc::invalid_state,
                 "channel hub: endpoint " + std::to_string(endpoint) + " is in use"};
  }
  return ChannelPort(std::move(hub), endpoint);
}

ChannelPort::~ChannelPort() {
  if (hub_ == nullptr) return;
  stop(true);
  hub_->endpoint(index_).attached.store(false, std::memory_order_release);
}

bool ChannelPort::stepped() const noexcept { return hub_->mode_ == SlotClock::Mode::stepped; }

std::span<const Fault> ChannelPort::faults() const noexcept {
  return hub_->endpoint(index_).faults;
}

Result<SampleTime> ChannelPort::start(SampleTime first, uint32_t step) {
  GSTACK_ASSERT(step > 0);
  ChannelHub::Endpoint& self = hub_->endpoint(index_);
  const std::string name = "channel endpoint " + std::to_string(index_);
  if (self.gate.is_open()) {
    return Error{Errc::invalid_state, name + " is already started"};
  }
  if (stepped() && self.silent.load(std::memory_order_acquire)) {
    return Error{Errc::invalid_state, name +
                                          " was stopped and the others went on without it; "
                                          "expect_restart() makes them wait"};
  }
  hub_->started_.store(true, std::memory_order_release);

  SampleTime at = first;
  if (!stepped()) {
    at = hub_->air_.begin(first, step);
  } else if (self.started) {
    const SampleTime earliest = self.received.load(std::memory_order_relaxed);
    if (first < earliest) at += (earliest - first + step - 1) / step * step;
  }
  // A block that is already partly final cannot be opened any more, so the sender gets all of it.
  const SampleTime begin = block_start(at);
  if (!self.started) self.first_sent = begin;
  self.started = true;
  self.gate.open();
  self.received.store(at, std::memory_order_release);
  self.sent.store(std::max(begin, self.sent.load(std::memory_order_relaxed)),
                  std::memory_order_release);
  self.received_changed.notify();
  self.sent_changed.notify();
  return at;
}

void ChannelPort::stop() noexcept { stop(false); }

bool ChannelPort::is_started() const noexcept { return hub_->endpoint(index_).gate.is_open(); }

void ChannelPort::stop(bool for_good) noexcept {
  ChannelHub::Endpoint& self = hub_->endpoint(index_);
  self.gate.close();
  for (const auto& other : hub_->endpoints_) {  // its threads may wait for any of them
    other->sent_changed.notify();
    other->received_changed.notify();
  }
  self.gate.wait_idle();
  if (stepped() && self.started && (for_good || !self.restartable)) {
    self.received.store(kForever, std::memory_order_release);
    self.received_changed.notify();
    // release: whoever sees the flag also sees the last `sent`.
    self.silent.store(true, std::memory_order_release);
    self.sent_changed.notify();
  }
}

PortStatus ChannelPort::receive(SampleTime t, std::span<cs16> out) noexcept {
  GSTACK_ASSERT(!out.empty() && out.size() <= kMaxSamples);
  ChannelHub::Endpoint& self = hub_->endpoint(index_);
  const SampleTime end = t + static_cast<SampleTime>(out.size());
  const CallGate::Call call(self.gate, CallGate::kReceive);

  if (stepped()) {
    for (const auto& other : hub_->endpoints_) {
      const SampleTime needed = end - self.delay_from[other->index];
      const bool ready = wait_for(other->sent_changed, self.gate, [&] {
        return other->silent.load(std::memory_order_acquire) ||
               other->sent.load(std::memory_order_acquire) >= needed;
      });
      if (!ready) return PortStatus::stopped;
    }
  } else {
    if (!self.gate.is_open()) return PortStatus::stopped;
    // Announces what is read before it looks at what is written; reserve() does the opposite. In
    // the single order of these four accesses at least one side sees the other and gives way.
    const SampleTime oldest = t - kHistory;
    self.reading.store(oldest, std::memory_order_seq_cst);
    for (const auto& link : self.links) {
      if (hub_->endpoint(link.from).reserved.load(std::memory_order_seq_cst) >
          oldest + int64_t{SampleRing::kSamples}) {
        self.reading.store(kForever, std::memory_order_release);
        return PortStatus::overrun;
      }
    }
  }

  std::array<SampleTime, ChannelHub::kMaxEndpoints> sent{};
  for (size_t l = 0; l < self.links.size(); ++l) {
    sent[l] = hub_->endpoint(self.links[l].from).sent.load(std::memory_order_acquire);
  }
  const bool plain =
      self.links.size() == 1 && self.links[0].path.is_plain() && self.noise.is_silent();
  for (SampleTime block = block_start(t); block < end; block += kBlockSamples) {
    Block samples;
    if (plain) {  // no arithmetic: a realtime simulation without impairments costs a copy
      const auto& link = self.links[0];
      if (!link.path.copy(hub_->endpoint(link.from).ring, sent[0], block, samples)) {
        samples.fill({});
      }
    } else {
      BlockSum sum{};
      for (size_t l = 0; l < self.links.size(); ++l) {
        const auto& link = self.links[l];
        link.path.add(hub_->endpoint(link.from).ring, sent[l], block, sum);
      }
      self.noise.add(block, sum);
      channel_kernels().round(sum, samples.data());
    }
    const SampleTime from = std::max(block, t), to = std::min(block + kBlockSamples, end);
    std::copy(samples.begin() + (from - block), samples.begin() + (to - block),
              out.begin() + (from - t));
  }

  if (stepped()) {
    skip_to(end);
  } else {
    // release: the reads above are over before a sender may write there again.
    self.reading.store(kForever, std::memory_order_release);
  }
  return PortStatus::ok;
}

void ChannelPort::skip_to(SampleTime t) noexcept {
  if (!stepped()) return;
  ChannelHub::Endpoint& self = hub_->endpoint(index_);
  self.received.store(t, std::memory_order_release);
  self.received_changed.notify();
}

SampleTime ChannelPort::sent() const noexcept {
  return hub_->endpoint(index_).sent.load(std::memory_order_relaxed);
}

PortStatus ChannelPort::reserve(SampleTime begin, SampleTime end) noexcept {
  ChannelHub::Endpoint& self = hub_->endpoint(index_);
  GSTACK_ASSERT(begin >= sent() && end > begin && end - begin <= int64_t{kMaxSamples});
  CallGate::Call call(self.gate, CallGate::kSend);
  const SampleTime overwritten = end + kSealed - int64_t{SampleRing::kSamples};

  if (stepped()) {
    // The silence before `begin` is final. Receivers must be able to pass it first: they could be
    // further behind than the ring is long.
    if (const SampleTime silence = block_start(begin); silence > sent()) {
      self.sent.store(silence, std::memory_order_release);
      self.sent_changed.notify();
    }
    for (const uint32_t listener : self.listeners) {
      ChannelHub::Endpoint& other = hub_->endpoint(listener);
      const bool ready = wait_for(other.received_changed, self.gate, [&] {
        // An endpoint that did not start yet may ask for everything since the first sample.
        const SampleTime needed =
            std::max(other.received.load(std::memory_order_acquire), self.first_sent);
        return needed - kHistory >= overwritten;
      });
      if (!ready) return PortStatus::stopped;
    }
  } else {
    if (!self.gate.is_open()) return PortStatus::stopped;
    self.reserved.store(end + kSealed, std::memory_order_seq_cst);  // see receive()
    for (const uint32_t listener : self.listeners) {
      if (hub_->endpoint(listener).reading.load(std::memory_order_seq_cst) < overwritten) {
        return PortStatus::overrun;
      }
    }
  }
  call.keep();  // until commit(), so that stop() never cuts a piece
  return PortStatus::ok;
}

void ChannelPort::put(SampleTime t, std::span<const cs16> samples) noexcept {
  ChannelHub::Endpoint& self = hub_->endpoint(index_);
  GSTACK_ASSERT(t >= sent());
  self.ring.put(t, samples);
}

void ChannelPort::commit(SampleTime end) noexcept {
  ChannelHub::Endpoint& self = hub_->endpoint(index_);
  self.ring.seal(end);
  self.sent.store(end, std::memory_order_release);
  if (stepped()) self.sent_changed.notify();
  self.gate.leave(CallGate::kSend);
}

int64_t ChannelPort::mono_at(SampleTime t) const noexcept { return hub_->air_.mono_at(t); }

bool ChannelPort::sleep_until(int64_t mono_ns) noexcept {
  return hub_->endpoint(index_).gate.sleep_until(mono_ns);
}

}  // namespace gstack::radio
