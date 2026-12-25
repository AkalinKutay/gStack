// The threads in realtime mode, as SCHED_FIFO threads and thus under rt_guard, with the realtime
// loopback radio. The time is virtual: it goes on when all threads sleep, so none of them is late
// because the machine is busy, and what is planned is all that goes wrong. radio_rx_test.cpp and
// radio_tx_test.cpp have what becomes of late threads.

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <map>
#include <memory>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

#include "gnb/front_end/front_end.h"
#include "radio/api/air_time.h"
#include "radio/loopback/channel_hub.h"
#include "tests/common/rt_guard/require.h"
#include "tests/gnb/front_end/front_end_test_util.h"
#include "tests/gnb/front_end/virtual_clock.h"

GSTACK_REQUIRE_RT_GUARD();

namespace gstack::gnb {
namespace {

using Mode = SlotClock::Mode;
using radio::ChannelHub;
using radio::TxStatus;

constexpr size_t kMaxSlots = 20'000;

rt::ThreadPlan fifo_plan() {
  rt::ThreadPlan plan = test_plan();
  const auto add = [&plan](const char* name, int priority) {
    rt::ThreadSpec spec;
    spec.name = name;
    spec.policy = rt::SchedPolicy::fifo;
    spec.priority = priority;
    plan.threads.push_back(spec);
  };
  add("radio-evt", 94);
  add("radio-rx", 90);
  add("radio-tx", 88);
  add("ran-slot", 80);
  return plan;
}

// Remembers what radio-tx sent. Written by radio-tx, read after it has ended.
class TapRadio final : public RadioDecorator {
 public:
  struct Sent {
    int64_t slot, called_ns;
    bool has_samples;  // of L1
    TxStatus status;
  };
  explicit TapRadio(std::unique_ptr<Radio> radio) : RadioDecorator(std::move(radio)) {
    sent.reserve(kMaxSlots);
  }

  TxStatus transmit(const radio::TxChunk& chunk) noexcept override {
    const int64_t now = radio::monotonic_ns();
    const TxStatus status = RadioDecorator::transmit(chunk);
    leads.sent(chunk, status);
    GSTACK_ASSERT(sent.size() < kMaxSlots);
    sent.push_back({chunk.time / kSlot, now, chunk.samples[0] != cs16{}, status});
    return status;
  }

  std::vector<Sent> sent;
  LeadCheck leads;
};

// ran-slot and L1 in one: every tick brings the samples of its target.
class Cell {
 public:
  struct Tick {
    int64_t slot, made_ns;
  };
  Cell(L1Link& link, const CellTiming& timing) : link_(link), timing_(timing) {
    ticks.reserve(kMaxSlots);
    missed.reserve(kMaxSlots);
    delivered.reserve(kMaxSlots);
  }
  void start(const rt::ThreadSpec& spec) {
    thread_.emplace(rt::Thread::start(spec, run, this).value());
  }
  void stop() {
    thread_->request_stop();
    link_.ran_slot.notify();
    thread_.reset();
  }

  std::vector<Tick> ticks;
  std::vector<int64_t> missed;
  std::atomic<size_t> tick_count{0};
  std::atomic<int> hold_back{0};  // so many of the next DL slots never come
  std::vector<Tick> delivered;

 private:
  static void run(void* self, const std::atomic<bool>& stop) noexcept {
    static_cast<Cell*>(self)->loop(stop);
  }
  void loop(const std::atomic<bool>& stop) noexcept {
    for (;;) {
      const uint32_t seen = link_.ran_slot.prepare();
      phy::PhyIndication indication{};
      while (link_.ind_tx.try_pop(indication)) missed.push_back(slot_index(indication.slot));
      while (link_.ind_slot.try_pop(indication)) {
        ticks.push_back(
            {slot_index(indication.slot), static_cast<int64_t>(indication.slot_tick.mono_ns)});
        tick_count.store(ticks.size());
        deliver(slot_index(indication.slot_tick.target));
      }
      phy::RxChunk chunk{};
      while (link_.rx_chunk.try_pop(chunk)) {
      }
      if (stop) return;
      link_.ran_slot.wait(seen);
    }
  }
  void deliver(int64_t slot) noexcept {
    const uint16_t dl = timing_.plan(slot).dl_symbols;
    if (dl == 0) return;
    if (hold_back > 0) {
      --hold_back;
      return;
    }
    if (link_.tx_slot.free_slots() == 0) return;  // takes the place over from radio-tx
    link_.tx_samples(slot)[0] = {1, 1};
    delivered.push_back({slot, radio::monotonic_ns()});
    static_cast<void>(link_.tx_slot.try_push({slot_point(slot), slot * kSlot, dl}));
    link_.radio_tx.notify();
  }

  L1Link& link_;
  const CellTiming& timing_;
  std::optional<rt::Thread> thread_;
};

TEST(FrontEndRealtime, EveryTickOnceAndEverySlotSentOrMissed) {
  const test::VirtualClock virtual_clock;
  const CellTiming timing = timing_for(k7D1S2U);
  const std::shared_ptr<ChannelHub> hub = ChannelHub::create(2, kRate, 1, Mode::realtime).value();
  hub->add_fault(0, {radio::FaultType::rx_overflow, 300 * kSlot, 5000});
  hub->add_fault(0, {radio::FaultType::rx_delay, 500 * kSlot, 1, 2'000'000});
  hub->add_fault(0, {radio::FaultType::device_error, 800 * kSlot + 7});
  const radio::ChannelPort observer = radio::ChannelPort::attach(hub, 1).value();
  SlotClock clock(Mode::realtime, kRate, kSlot, 0);
  radio::RadioEnv env;
  env.hub = hub;
  env.clock = &clock;
  TapRadio radio(radio::make_radio("loopback", env).value());
  const rt::ThreadPlan plan = fifo_plan();
  const std::unique_ptr<L1Link> link = L1Link::create(kSlot, plan).value();
  FrontEndConfig config;
  config.radio = radio_config();
  config.tdd = k7D1S2U;
  const std::unique_ptr<FrontEnd> front_end =
      FrontEnd::create(config, plan, radio, clock, *link).value();
  ASSERT_TRUE(front_end->open());
  SilentL1 l1;
  Cell cell(*link, timing);
  cell.start(*plan.find("ran-slot"));
  const FrontEndMetrics metrics;

  // A clock that is much older than the time axis: without the first observe() all ticks up to now
  // would be overdue.
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  link->running = true;
  const Result<void> started = front_end->start(l1);
  ASSERT_TRUE(started) << started.error().message;

  const auto wait_for_ticks = [&](size_t count) {
    while (cell.tick_count < count) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  };
  wait_for_ticks(100);
  cell.hold_back = 4;
  RadioStatus status;
  while (status.state != RadioState::restart) status = front_end->wait_status(status, 60'000);
  EXPECT_EQ(status.cause, RestartCause::device_error);
  // ran-slot gets its ticks until the cell is stopped.
  wait_for_ticks(cell.tick_count + 10);
  link->running = false;
  std::this_thread::sleep_for(std::chrono::milliseconds(5));
  const size_t before = cell.tick_count;
  ASSERT_TRUE(front_end->restart());
  EXPECT_EQ(front_end->status(), RadioStatus{});
  EXPECT_EQ(cell.tick_count.load(), before);
  link->running = true;
  wait_for_ticks(before + 100);
  front_end->stop();
  cell.stop();

  // In order, without gaps but for the time without a cell, and none before its samples were there.
  size_t gaps = 0;
  for (size_t i = 0; i < cell.ticks.size(); ++i) {
    const Cell::Tick& tick = cell.ticks[i];
    if (i != 0 && tick.slot != cell.ticks[i - 1].slot + 1) {
      EXPECT_GT(tick.slot, cell.ticks[i - 1].slot);
      EXPECT_EQ(i, before);
      ++gaps;
    }
    ASSERT_GE(tick.made_ns, observer.mono_at(tick.slot * kSlot - 300)) << tick.slot;
  }
  EXPECT_EQ(gaps, 1U);

  // One call of transmit() per slot, and one SlotMissed for every DL slot that did not go out.
  std::map<int64_t, int> missed;
  for (const int64_t slot : cell.missed) EXPECT_EQ(++missed[slot], 1) << slot;
  const std::vector<TapRadio::Sent>& sent = radio.sent;
  size_t streams = 1, cut_off = 0;
  for (size_t i = 0; i < sent.size(); ++i) {
    if (i != 0 && sent[i].slot != sent[i - 1].slot + 1) {
      EXPECT_GT(sent[i].slot, sent[i - 1].slot);
      ++streams;
    }
    if (timing.plan(sent[i].slot).dl_symbols == 0) continue;
    if (sent[i].slot >= cell.ticks[0].slot + 3 && sent[i].slot <= cell.ticks[before - 1].slot) {
      const bool on_air = sent[i].has_samples && sent[i].status == TxStatus::ok;
      EXPECT_EQ(missed.count(sent[i].slot), on_air ? 0U : 1U) << sent[i].slot;
    }
    if (sent[i].has_samples) continue;
    // It went out as zeros at the cutoff, or because a later slot was there. The same holds without
    // a cell: otherwise its first slots would be sent already when it starts.
    const bool cutoff = sent[i].called_ns >= observer.mono_at(sent[i].slot * kSlot) - 250'000;
    const bool later =
        std::any_of(cell.delivered.begin(), cell.delivered.end(), [&](const Cell::Tick& delivered) {
          return delivered.slot > sent[i].slot && delivered.made_ns <= sent[i].called_ns;
        });
    EXPECT_TRUE(cutoff || later) << sent[i].slot;
    if (!later) ++cut_off;
  }
  EXPECT_EQ(streams, 2U);
  EXPECT_GE(cut_off, 1U);
  EXPECT_EQ(radio.leads.without_lead.load(), 0);

  const metrics::Histogram::Snapshot latency = metrics.tick_latency_us.snapshot(),
                                     sending = metrics.radio_tx_us.snapshot();
  EXPECT_LE(latency.max, 250U);  // us, also of the ticks whose samples came 2 ms late
  std::printf(
      "tick after its slot began: mean %llu, max %llu us; transmit(): mean %llu, max %llu us;"
      " %zu ticks, %zu slots missed\n",
      static_cast<unsigned long long>(latency.sum / latency.count),
      static_cast<unsigned long long>(latency.max),
      static_cast<unsigned long long>(sending.sum / sending.count),
      static_cast<unsigned long long>(sending.max), cell.ticks.size(), cell.missed.size());
}

}  // namespace
}  // namespace gstack::gnb
