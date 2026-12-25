// ran-up with the real PDCP under UL loads that the MAC lets through (ran-protocols.md 2.7), up to
// the peak rate of 40 MHz, 43.4 Mb/s (2.13). The clock is stepped by what the work costs on an E
// core (up_bench), so that the runs do not depend on the machine.

#include <gtest/gtest.h>

#include <algorithm>
#include <cstring>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "common/metrics/metrics.h"
#include "ran/pdcp/pdcp.h"
#include "tests/ran/up/support.h"
#include "tests/ran/up/ul_source.h"

namespace gstack::ran {
namespace {

using namespace test;

#if defined(__SANITIZE_THREAD__) || defined(__SANITIZE_ADDRESS__)
constexpr int kUlSlots = 160;
#else
constexpr int kUlSlots = 400;  // 1 s
#endif
constexpr uint64_t kUlSlotUs = 2500;  // one of the five slots of the TDD pattern
constexpr int kLongGap = 32;          // slots: 80 ms, t-Reordering of an AM DRB
constexpr int kHarqGap = 6;           // 15 ms, two HARQ retransmissions of 7 ms (2.4.1)
// 43.4 Mb/s in slots of 2.5 ms
constexpr uint32_t kPeakBytes = 13'562;
constexpr size_t kHeaders = 9;  // of MAC (2), RLC (3), PDCP (3) and SDAP (1), at least

// Lets the time go on with every message that ran-up gives to PDCP.
class SlowPdcp final : public IDrbPdcpFactory {
 public:
  SlowPdcp(IDrbPdcpFactory& real, Time& time) : real_(real), time_(time) {}
  DrbPdcp open(const BearerId& bearer, const PdcpConfig& config, const SecurityConfig& security,
               IDrbSink& sink) noexcept override {
    const DrbPdcp pdcp = real_.open(bearer, config, security, sink);
    entities_.push_back({.real = pdcp, .rx = std::make_unique<Rx>(*pdcp.rx, time_)});
    return {.tx = pdcp.tx, .rx = entities_.back().rx.get()};
  }
  void close(const DrbPdcp& drb) noexcept override {
    const auto it = std::find_if(entities_.begin(), entities_.end(),
                                 [&](const Entity& entity) { return entity.rx.get() == drb.rx; });
    GSTACK_ASSERT(it != entities_.end());
    real_.close(it->real);
    entities_.erase(it);
  }

 private:
  struct Rx final : public IPdcpRx {
    Rx(IPdcpRx& to, Time& of) : real(to), time(of) {}
    void on_sdu(const RlcRxSdu& sdu) noexcept override {
      time.advance_us(1);
      real.on_sdu(sdu);
    }
    void tick(uint64_t now_us) noexcept override { real.tick(now_us); }
    void reconfigure(const PdcpConfig& config) noexcept override { real.reconfigure(config); }
    void reestablish(uint16_t epoch, const SecurityConfig& keys) noexcept override {
      real.reestablish(epoch, keys);
    }
    uint16_t active_epoch() const noexcept override { return real.active_epoch(); }
    IPdcpRx& real;
    Time& time;
  };
  struct Entity {
    DrbPdcp real;
    std::unique_ptr<Rx> rx;
  };
  IDrbPdcpFactory& real_;
  Time& time_;
  std::vector<Entity> entities_;
};

class UlLoad : public testing::Test {
 public:
  ~UlLoad() override {
    up.reset();
    for (RlcRxSdu message{}; rings->ul_sdu.try_pop(message);) {
      BufferPtr::adopt(message.sdu);
    }
  }
  UlLoad(const UlLoad&) = delete;
  UlLoad& operator=(const UlLoad&) = delete;

 protected:
  UlLoad() = default;

  static constexpr size_t kVoice = 100;  // bytes; no other packet has this size
  static constexpr size_t kCalls = 16;   // UEs with a packet every 20 ms

  // The first `ues` have the load and, if they have two DRBs, a call on the second one. The others
  // have a call only.
  void start(size_t ues, const UlSource::Options& options = {}) {
    ues_ = ues;
    drbs_ = options.drbs;
    source = std::make_unique<UlSource>(ues + kCalls, options);
    n3.when_sent = [this] { time.advance_us(n3.batches.back() * 5 / 2); };
    for (size_t ue = 0; ue < ues + kCalls; ++ue) {
      GSTACK_ASSERT(rings->up_cmd.try_push(add_session(UlSource::key(ue), kSession)));
      for (size_t drb = 0; drb < options.drbs; ++drb) {
        GSTACK_ASSERT(rings->up_cmd.try_push(UlSource::add_drb_command(ue, drb, true)));
      }
      while (up->run_once()) {
      }
    }
    start_us_ = time.now_us();
  }
  // SDUs of the UE in the next slot
  void add(size_t ue, size_t bytes, size_t count = 1) {
    for (size_t i = 0; i < count; ++i) {
      messages.push_back(source->make(ue, bytes, time.now_us()));
    }
  }
  // The UL slot with what was added, and the calls. ran-up works on it until the next one.
  void slot() {
    for (size_t ue = drbs_ > 1 ? 0 : ues_; ue < ues_ + kCalls; ++ue) {
      if ((slots_ + ue) % 8 == 0) {
        if (ue >= ues_) {
          source->end_block(ue);  // the others send it behind their load
        }
        messages.push_back(source->make(ue, kVoice, time.now_us(), ue < ues_ ? 1 : 0));
        ++voice_sent;
      }
    }
    ++slots_;
    for (const RlcRxSdu& message : messages) {
      if (message.sdu.block != nullptr && !rings->ul_sdu.try_push(message)) {
        BufferPtr::adopt(message.sdu);
        ++ring_full;
      }
    }
    messages.clear();
    const uint64_t next = start_us_ + slots_ * kUlSlotUs;
    while (time.now_us() < next) {
      const uint64_t before = time.now_us();
      const bool more = up->run_once();
      busy_us += time.now_us() - before;
      longest_turn_us = std::max(longest_turn_us, time.now_us() - before);
      source->held();
      read_n3();
      if (!more && time.now_us() < next) {
        time.advance_us(std::min<uint64_t>(next - time.now_us(), 1000));  // run() sleeps
      }
    }
  }
  double busy() const {
    return static_cast<double>(busy_us) / static_cast<double>(time.now_us() - start_us_);
  }
  uint64_t dropped() const { return dropped_.value() - dropped_before_; }

  Time time;
  std::unique_ptr<fakes::Rings> rings = std::make_unique<fakes::Rings>();
  std::unique_ptr<FdNotifier> wake = std::move(FdNotifier::create()).value();
  std::unique_ptr<FdNotifier> ran_cp = std::move(FdNotifier::create()).value();
  Pool packets{2304, 16'384}, large{9344, 512};
  std::unique_ptr<UlSource> source;
  UpEvents events{rings->up_evt, *ran_cp};
  FakeN3 n3{events};
  std::unique_ptr<ISdap> sdap = make_sdap();
  std::unique_ptr<IDrbPdcpFactory> pdcp = make_drb_pdcp_factory(
      PdcpSide::Gnb, {.out = rings->dl_sdu, .packets = *packets, .large_packets = *large});
  SlowPdcp slow_pdcp{*pdcp, time};
  std::unique_ptr<RanUp> up = std::move(RanUp::create({.pdcp = slow_pdcp,
                                                       .sdap = *sdap,
                                                       .n3 = n3,
                                                       .events = events,
                                                       .up_cmd = rings->up_cmd,
                                                       .ul_sdu = rings->ul_sdu,
                                                       .rlc_status = rings->rlc_status,
                                                       .dl_sdu = rings->dl_sdu,
                                                       .wake = *wake,
                                                       .clock = time.clock()}))
                                  .value();

  std::vector<RlcRxSdu> messages;  // of the next slot
  size_t voice_sent = 0, voice_received = 0, received = 0, ring_full = 0;
  uint64_t longest_voice_us = 0, longest_turn_us = 0, busy_us = 0;

 private:
  void read_n3() {
    for (const FakeN3::Sent& sent : n3.sent) {
      if (sent.sdu.size() != kVoice) {
        ++received;
        continue;
      }
      uint64_t stamp = 0;
      std::memcpy(&stamp, sent.sdu.data(), sizeof(stamp));
      longest_voice_us = std::max(longest_voice_us, time.now_us() - stamp);
      ++voice_received;
    }
    n3.sent.clear();
    n3.batches.clear();
  }

  metrics::Counter& dropped_ = metrics::counter("up_dropped", "n3_queue");
  const uint64_t dropped_before_ = dropped_.value();
  size_t ues_ = 0, drbs_ = 1;
  uint64_t start_us_ = 0, slots_ = 0;
};

// --- Floods: what is too much is dropped, and nobody else notices --------------------------------

// 278 400 SDUs a second. The calls of the same UEs go on, too.
TEST_F(UlLoad, EightUesThatFillEverySlotWithTinySdus) {
  start(8, {.drbs = 2});
  for (int i = 0; i < kUlSlots; ++i) {
    for (size_t ue = 0; ue < 8; ++ue) {
      source->end_block(ue);
      add(ue, 1, 87);
    }
    slot();
  }
  EXPECT_GT(dropped(), 0U);
  EXPECT_EQ(voice_received, voice_sent);
  EXPECT_LE(longest_voice_us, 3000U);
  EXPECT_LE(longest_turn_us, 2000U);
  // The queue has 80 and one for each UE at most; two slots of the ring come on top.
  EXPECT_LE(source->most_held().transport, 80U + 24U + 16U);
  EXPECT_EQ(source->failures(), 0U);
  EXPECT_EQ(ring_full, 0U);
  EXPECT_LE(busy(), 0.70);
}

TEST_F(UlLoad, OneUeThatFillsEverySlotWithTinySdus) {
  start(1, {.drbs = 2});
  for (int i = 0; i < kUlSlots; ++i) {
    source->end_block(0);
    add(0, 1, 472);
    slot();
  }
  EXPECT_GT(dropped(), 0U);
  EXPECT_EQ(voice_received, voice_sent);
  EXPECT_LE(longest_voice_us, 3000U);
  EXPECT_LE(source->most_held().transport, 40U + 2U + kCalls);
  EXPECT_EQ(source->failures(), 0U);
  EXPECT_LE(busy(), 0.60);
}

// --- Real traffic: nothing is dropped ------------------------------------------------------------

class UlPeak : public UlLoad {
 protected:
  // UEs that share the peak rate, with SDUs of one size
  void start_peak(size_t ues, size_t bytes) {
    peak_ues_ = ues;
    bytes_ = bytes;
    start(ues, {.block_bytes = kPeakBytes / static_cast<uint32_t>(ues)});
  }
  void peak_slot() {
    due_ += static_cast<double>(kPeakBytes) / static_cast<double>(peak_ues_ * (bytes_ + kHeaders));
    for (; due_ >= 1; --due_) {
      for (size_t ue = 0; ue < peak_ues_; ++ue) {
        add(ue, bytes_);
        ++sent_;
      }
    }
    slot();
  }
  // The first SDU of every UE is missing. What comes behind it in the next slots is delivered at
  // once, while the UEs go on.
  void gap(int slots) {
    for (size_t ue = 0; ue < peak_ues_; ++ue) {
      add(ue, bytes_);
    }
    std::vector<RlcRxSdu> missing;
    std::swap(missing, messages);
    sent_ += peak_ues_;
    for (int i = 0; i < slots; ++i) {
      peak_slot();
    }
    EXPECT_EQ(received, 0U);
    std::swap(missing, messages);
    for (int i = 0; i < 20; ++i) {
      peak_slot();
    }
  }
  void expect_all() {
    for (int i = 0; i < 40; ++i) {
      slot();
    }
    EXPECT_EQ(dropped(), 0U);
    EXPECT_EQ(received, sent_);
    EXPECT_EQ(voice_received, voice_sent);
    EXPECT_EQ(source->failures(), 0U);
    EXPECT_EQ(ring_full, 0U);
  }

 private:
  size_t peak_ues_ = 0, bytes_ = 0, sent_ = 0;
  double due_ = 0;
};

class UlPeakOf : public UlPeak, public testing::WithParamInterface<size_t> {};

TEST_P(UlPeakOf, GoesThrough) {
  start_peak(1, GetParam());
  for (int i = 0; i < kUlSlots; ++i) {
    peak_slot();
  }
  expect_all();
  EXPECT_LE(longest_voice_us, 3000U);
}

TEST_P(UlPeakOf, GoesThroughAfterAGap) {
  start_peak(1, GetParam());
  gap(kLongGap);
  expect_all();
}

// A slot that nobody could decode leaves a gap in the data of all its UEs.
TEST_P(UlPeakOf, GoesThroughAfterAGapOfEightUes) {
  start_peak(8, GetParam());
  gap(kHarqGap);
  expect_all();
}

INSTANTIATE_TEST_SUITE_P(Bytes, UlPeakOf, testing::Values(40, 60, 101, 300, 1400));

// Most SDUs go across the end of a transport block: these wait in pkt_slot.
TEST_F(UlPeak, GapsOfEightUesInSmallBlocks) {
  start_peak(8, 1400);
  gap(kLongGap);
  expect_all();
  EXPECT_GT(source->most_held().small, 100U);
}

}  // namespace
}  // namespace gstack::ran
