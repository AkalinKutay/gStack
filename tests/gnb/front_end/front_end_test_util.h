#pragma once

#include <gtest/gtest.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <utility>
#include <vector>

#include "common/buffer/spsc_ring.h"
#include "common/rt/guard.h"
#include "common/rt/thread_plan.h"
#include "common/time/slot_clock.h"
#include "common/types.h"
#include "gnb/front_end/cell_timing.h"
#include "gnb/front_end/front_end_metrics.h"
#include "gnb/front_end/l1_link.h"
#include "gnb/front_end/radio_shared.h"
#include "phy/api/l1.h"
#include "radio/api/radio.h"

namespace gstack::gnb {

// 20 MHz (phy.md 1.2, platform.md 1.3). A slot is 6 packets; the UL window begins 300 samples
// early.
constexpr uint32_t kRate = 23'040'000;
constexpr int64_t kSlot = 11'520, kPacket = 1920;

// The patterns of phy.md 1.5: S is slot 7 with DL 0-5 and UL 10-13, U are 8 and 9; S is slot 3 with
// DL 0-9 and UL 12-13, U is 4.
constexpr phy::TddPattern k7D1S2U{10, 7, 6, 2, 4};
constexpr phy::TddPattern kDddsu{5, 3, 10, 1, 2};

inline CellTiming timing_for(const phy::TddPattern& tdd, uint32_t tx_lead_samples = 230) {
  return CellTiming::create({.sample_rate_hz = kRate,
                             .slot_samples = kSlot,
                             .n_ta_offset_tc = 25'600,
                             .tx_lead_samples = tx_lead_samples,
                             .tx_tail_samples = 230,
                             .tdd = tdd})
      .value();
}

inline radio::RadioConfig radio_config() {
  radio::RadioConfig config;
  config.sample_rate_hz = kRate;
  config.slot_samples = kSlot;
  config.samples_per_packet = kPacket;
  config.tx_lead_samples = config.tx_tail_samples = 230;
  config.tx_min_lead_us = 100;
  return config;
}

// realtime: off
inline rt::ThreadPlan test_plan() {
  rt::ThreadPlan plan;
  plan.page_size = PageSize::k4K;
  plan.fallback = rt::ThreadSpec{};
  plan.fallback->name = "unplanned";
  plan.fallback->spin_us = 0;
  return plan;
}

// Passes all calls on to another radio.
class RadioDecorator : public radio::Radio {
 public:
  explicit RadioDecorator(std::unique_ptr<Radio> radio) : radio_(std::move(radio)) {}

  Result<radio::RadioCaps> open(const radio::RadioConfig& config) override {
    return radio_->open(config);
  }
  Result<void> start(SampleTime first_rx) override { return radio_->start(first_rx); }
  void stop() noexcept override { radio_->stop(); }
  radio::RxResult receive(std::span<cs16> dst, int64_t deadline_ns) noexcept override {
    return radio_->receive(dst, deadline_ns);
  }
  radio::TxStatus transmit(const radio::TxChunk& chunk) noexcept override {
    return radio_->transmit(chunk);
  }
  bool wait_event(radio::RadioEvent& event, uint32_t timeout_ms) noexcept override {
    return radio_->wait_event(event, timeout_ms);
  }

 private:
  std::unique_ptr<Radio> radio_;
};

// Every burst begins with its lead at the end of a slot (platform.md 3.1). Only after a late slot
// inside of a burst the next one goes on at its first sample: the radio adds the lead then.
class LeadCheck {
 public:
  void sent(const radio::TxChunk& chunk, radio::TxStatus status) noexcept {
    const bool from_first_sample = chunk.n_active != 0 && chunk.active[0].begin == 0;
    if (from_first_sample && !in_burst_) ++without_lead;
    const bool goes_on = chunk.n_active != 0 && chunk.burst_continues;
    in_burst_ = goes_on &&
                (status == radio::TxStatus::ok || (status == radio::TxStatus::late && in_burst_));
  }
  std::atomic<int> without_lead{0};

 private:
  bool in_burst_ = false;
};

class CheckedRadio final : public RadioDecorator {
 public:
  using RadioDecorator::RadioDecorator;
  radio::TxStatus transmit(const radio::TxChunk& chunk) noexcept override {
    const radio::TxStatus status = RadioDecorator::transmit(chunk);
    leads.sent(chunk, status);
    return status;
  }
  LeadCheck leads;
};

// An L1 that only the rings of the test talk to.
class SilentL1 final : public phy::L1 {
 public:
  Result<void> open(const phy::L1Ports&) override { return {}; }
  void close() noexcept override {}
  Notifier& dl_notifier() noexcept override { return dl_; }
  Notifier& ul_notifier() noexcept override { return ul_; }
  void step(SlotPoint) noexcept override {}
  uint32_t dl_budget_us() const noexcept override { return 220; }

 private:
  Notifier dl_, ul_;
};

// The decisions of realtime mode in virtual time: with a stepped clock no wait takes any time, so
// one thread calls the loops one after the other and every run is the same. What has not come by
// the time of a call comes too late.
struct VirtualTime {
  explicit VirtualTime(const phy::TddPattern& tdd, SlotClock::Mode mode = SlotClock::Mode::stepped,
                       uint32_t tx_lead_samples = 230)
      : clock(mode, kRate, kSlot, 0), timing(timing_for(tdd, tx_lead_samples)) {}

  RadioEnvironment environment(radio::Radio& radio, bool stepped = false) {
    return {.radio = radio,
            .clock = clock,
            .timing = timing,
            .link = *link,
            .l1 = l1,
            .shared = shared,
            .metrics = metrics,
            .stepped = stepped,
            .packet_samples = kPacket,
            .tick_to_target = 3,
            .tx_cutoff_ns = 250'000};
  }

  SlotClock clock;
  const CellTiming timing;
  std::unique_ptr<L1Link> link = L1Link::create(kSlot, test_plan()).value();
  SilentL1 l1;
  RadioShared shared;
  FrontEndMetrics metrics;
  std::atomic<bool> stop{false};
};

// The counters live as long as the process.
class CounterDelta {
 public:
  explicit CounterDelta(const metrics::Counter& counter)
      : counter_(counter), before_(counter.value()) {}
  uint64_t operator()() const { return counter_.value() - before_; }

 private:
  const metrics::Counter& counter_;
  uint64_t before_;
};

template <class T, size_t N>
std::vector<T> pop_all(SpscRing<T, N>& ring) {
  std::vector<T> all;
  for (T value{}; ring.try_pop(value);) all.push_back(value);
  return all;
}

}  // namespace gstack::gnb
