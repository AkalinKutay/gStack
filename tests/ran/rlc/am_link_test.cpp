#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <map>
#include <random>
#include <set>
#include <span>
#include <utility>
#include <vector>

#include "tests/common/rt_guard/require.h"
#include "tests/ran/rlc/am_test_bench.h"

GSTACK_REQUIRE_RT_GUARD();

// Two entities that talk to each other over transport blocks that get lost, overtake each other and
// come twice. The auditor of each end checks every step against TS 38.322; the ends check that
// every SDU arrives exactly once and unchanged.
namespace gstack::ran {
namespace {

using Random = std::mt19937;

struct Conditions {
  double loss = 0.1;       // of a transport block, after HARQ
  double duplicate = 0.0;  // the peer decoded it, but its ACK was lost
  uint32_t max_delay_slots = 12;
  uint32_t max_block_bytes = 3000;
  uint32_t min_sdu_bytes = 8, max_sdu_bytes = 120;
  double sdu_refused = 0.0, status_refused = 0.0;
  double reestablish = 0.0;  // in a slot
  uint32_t window = 8192;
};

class LinkEnd final : public IRlcSink {
 public:
  LinkEnd(const RlcConfig& config, const Conditions& conditions, uint32_t seed)
      : conditions_(conditions),
        random_(seed),
        data_("data", 2304, 9000),
        air_("air", 4096, 4),
        small_("small", 2304, 128),
        large_("large", 9344, 128),
        factory_({.entities = 1,
                  .am_window = conditions.window,
                  .dl_sdus = 9000,
                  .assembly_blocks = 128,
                  .assembly_large_blocks = 128},
                 *small_, *large_),
        auditor_(config, conditions.window, 9344, *this) {
    auditor_.attach(factory_.open(bearer_, config, auditor_));
  }

  IRlcEntity& rlc() { return auditor_; }
  const AmAuditor& auditor() const { return auditor_; }

  // Keeps some data waiting, as PDCP does.
  void feed(uint64_t total, SlotPoint slot) {
    while (pushed_ < total && fill_ < 4000 && pushed_ - delivered_ < 8000) {
      const uint32_t size = std::uniform_int_distribution(conditions_.min_sdu_bytes,
                                                          conditions_.max_sdu_bytes)(random_);
      BufferPtr block = data_->try_acquire();
      ASSERT_TRUE(block);
      block.set_window(16, size);
      const std::span<uint8_t> bytes = block.bytes();
      for (size_t i = 0; i < size; ++i) {
        bytes[i] = byte_of_sdu(pushed_, i);
      }
      fill_ += size;
      rlc().push_sdu({.bearer = bearer_,
                      .sdu = block.release(),
                      .pdcp_sn = static_cast<uint32_t>(pushed_),
                      .arrival_us = slot_index(slot) * 500});
      ++pushed_;
    }
  }
  // One transport block.
  std::vector<Bytes> fill_block(uint32_t bytes, SlotPoint slot) {
    std::vector<Bytes> pdus;
    if (chance(0.1)) {
      rlc().pending_bytes(slot);
    }
    while (bytes > 0) {
      Bytes pdu(bytes);
      const size_t size = rlc().pull_pdu(pdu, slot);
      if (size == 0) {
        break;
      }
      pdu.resize(size);
      bytes -= static_cast<uint32_t>(size);
      pdus.push_back(std::move(pdu));
    }
    return pdus;
  }
  void receive(const Bytes& pdu, SlotPoint slot) {
    BufferPtr block = air_->try_acquire();
    ASSERT_TRUE(block);
    ASSERT_LE(pdu.size(), block.bytes().size());
    std::copy(pdu.begin(), pdu.end(), block.bytes().begin());
    rlc().on_pdu(BufferView(block, 0, static_cast<uint32_t>(pdu.size())), slot);
  }
  // PDCP sends the SDUs again that were not acknowledged; the receiver throws duplicates away.
  void reestablish(uint16_t epoch) {
    rlc().reestablish(epoch);
    bearer_.epoch = epoch;
    fill_ = 0;
    pushed_ = delivered_;
    ++reestablished_;
  }

  bool on_sdu(const RlcRxSdu& sdu) noexcept override {
    if (chance(conditions_.sdu_refused)) {
      return false;
    }
    const BufferPtr data = BufferPtr::adopt(sdu.sdu);
    const std::span<const uint8_t> bytes = data.bytes();
    uint64_t number = 0;
    EXPECT_GE(bytes.size(), sizeof number);
    std::memcpy(&number, bytes.data(), sizeof number);
    bool unchanged = true;
    for (size_t i = 0; i < bytes.size(); ++i) {
      unchanged = unchanged && bytes[i] == byte_of_sdu(number, i);
    }
    EXPECT_TRUE(unchanged);
    if (number < received_ || !ahead_.insert(number).second) {
      ++duplicates_;
    }
    while (ahead_.erase(received_) != 0) {
      ++received_;
    }
    return true;
  }
  bool on_status(const RlcStatus& status) noexcept override {
    if (chance(conditions_.status_refused)) {
      return false;
    }
    if (status.type == RlcStatus::Type::TxFill) {
      fill_ = status.value;
    } else {
      EXPECT_GT(status.value + 1, delivered_);
      delivered_ = status.value + 1;
    }
    return true;
  }
  void on_max_retx(const BearerId&) noexcept override { ++max_retx_; }

  uint64_t delivered() const { return delivered_; }  // acknowledged, without a gap
  uint64_t received() const { return received_; }    // from the peer, without a gap
  uint64_t duplicates() const { return duplicates_; }
  uint64_t max_retx() const { return max_retx_; }
  uint64_t reestablished() const { return reestablished_; }

  bool chance(double p) { return p > 0 && std::uniform_real_distribution<>(0, 1)(random_) < p; }

 private:
  // The number of the SDU, low byte first as in memory, and a pattern
  static uint8_t byte_of_sdu(uint64_t number, size_t i) {
    return static_cast<uint8_t>(i < sizeof number ? number >> (8 * i) : number * 7 + i * 13);
  }

  const Conditions conditions_;
  Random random_;
  TestPool data_, air_, small_, large_;
  RlcFactory factory_;
  AmAuditor auditor_;
  BearerId bearer_ = kBearer;
  uint32_t fill_ = 0;
  uint64_t pushed_ = 0, delivered_ = 0, received_ = 0;
  uint64_t duplicates_ = 0, max_retx_ = 0, reestablished_ = 0;
  std::set<uint64_t> ahead_;
};

struct Result {
  uint64_t checks, retransmitted_bytes, duplicates, max_retx, slots, reestablished;
};

Result run_link(const RlcConfig& config, const Conditions& conditions, uint64_t sdus_a,
                uint64_t sdus_b, uint32_t seed) {
  Random random(seed);
  const auto chance = [&](double p) { return std::uniform_real_distribution<>(0, 1)(random) < p; };
  LinkEnd a(config, conditions, seed + 1);
  LinkEnd b(config, conditions, seed + 2);
  struct Block {
    bool to_b;
    std::vector<Bytes> pdus;
  };
  std::multimap<int64_t, Block> air;  // by arrival
  uint16_t epoch = kBearer.epoch;

  int64_t now = kSlotPointPeriod - 1000;
  const int64_t start = now;
  const auto done = [&] {
    return a.delivered() == sdus_a && b.delivered() == sdus_b && b.received() == sdus_a &&
           a.received() == sdus_b;
  };
  for (; !done() && !testing::Test::HasFailure(); ++now) {
    const SlotPoint slot = slot_point(now);
    if (now - start > int64_t{2000} * 60 * 2) {
      ADD_FAILURE() << "no progress: " << a.delivered() << ' ' << b.delivered();
      break;
    }
    // As in ran-protocols.md 2.1: PDUs, tick, SDUs, transport blocks
    for (auto it = air.begin(); it != air.end() && it->first <= now; it = air.erase(it)) {
      for (const Bytes& pdu : it->second.pdus) {
        (it->second.to_b ? b : a).receive(pdu, slot);
      }
    }
    a.rlc().tick(slot);
    b.rlc().tick(slot);
    if (chance(conditions.reestablish)) {
      ++epoch;
      air.clear();
      a.reestablish(epoch);
      b.reestablish(epoch);
    }
    a.feed(sdus_a, slot);
    b.feed(sdus_b, slot);
    for (const bool to_b : {true, false}) {
      const auto bytes = std::uniform_int_distribution(1U, conditions.max_block_bytes)(random);
      std::vector<Bytes> pdus = (to_b ? a : b).fill_block(bytes, slot);
      if (pdus.empty() || chance(conditions.loss)) {
        continue;
      }
      const auto arrival = [&] {
        return now + std::uniform_int_distribution(1U, conditions.max_delay_slots)(random);
      };
      if (chance(conditions.duplicate)) {
        air.emplace(arrival(), Block{to_b, pdus});
      }
      air.emplace(arrival(), Block{to_b, std::move(pdus)});
    }
  }
  EXPECT_EQ(b.received(), sdus_a);
  EXPECT_EQ(a.received(), sdus_b);
  EXPECT_EQ(a.delivered(), sdus_a);
  EXPECT_EQ(b.delivered(), sdus_b);
  return {
      .checks = a.auditor().checks() + b.auditor().checks(),
      .retransmitted_bytes = a.auditor().retransmitted_bytes() + b.auditor().retransmitted_bytes(),
      .duplicates = a.duplicates() + b.duplicates(),
      .max_retx = a.max_retx() + b.max_retx(),
      .slots = static_cast<uint64_t>(now - start),
      .reestablished = a.reestablished()};
}

void report(const Result& result) {
  std::cout << "checks " << result.checks << ", retransmitted bytes " << result.retransmitted_bytes
            << ", slots " << result.slots << '\n';
}

// ran-protocols.md 13.1: 10^6 SDUs without loss and duplicate. The SN goes around four times.
TEST(AmLink, MillionSdusEighteenBitSn) {
  const Conditions conditions{.loss = 0.05, .duplicate = 0.02, .max_sdu_bytes = 60};
  const Result result = run_link(drb_config(), conditions, 800'000, 200'000, 1);
  report(result);
  EXPECT_EQ(result.duplicates, 0U);
  EXPECT_EQ(result.max_retx, 0U);
  EXPECT_GT(result.retransmitted_bytes, 1'000'000U);
}

TEST(AmLink, TwelveBitSn) {
  const Conditions conditions{.loss = 0.1, .duplicate = 0.05, .max_block_bytes = 2000};
  const Result result = run_link(srb_config(), conditions, 50'000, 50'000, 2);
  report(result);
  EXPECT_EQ(result.duplicates, 0U);
}

TEST(AmLink, LargeSdusInManySegments) {
  const Conditions conditions{.loss = 0.1,
                              .duplicate = 0.05,
                              .max_block_bytes = 500,
                              .min_sdu_bytes = 1000,
                              .max_sdu_bytes = 2200};
  RlcConfig config = drb_config();
  config.max_retx_threshold = 0xFF;
  EXPECT_EQ(run_link(config, conditions, 3000, 1000, 3).duplicates, 0U);
}

TEST(AmLink, FullRings) {
  Conditions conditions{.loss = 0.05, .duplicate = 0.02};
  conditions.sdu_refused = 0.05;
  conditions.status_refused = 0.2;
  EXPECT_EQ(run_link(drb_config(), conditions, 20'000, 20'000, 4).duplicates, 0U);
}

TEST(AmLink, SmallWindowStallsAndGoesOn) {
  Conditions conditions{.loss = 0.2};
  conditions.window = 32;
  RlcConfig config = drb_config();
  config.max_retx_threshold = 0xFF;
  EXPECT_EQ(run_link(config, conditions, 10'000, 10'000, 5).duplicates, 0U);
}

// Half of all transport blocks are lost: maxRetxThreshold is reached, and the link still works.
TEST(AmLink, HeavyLoss) {
  const Conditions conditions{.loss = 0.5, .max_delay_slots = 40, .max_block_bytes = 1000};
  RlcConfig config = srb_config();
  config.max_retx_threshold = 4;
  const Result result = run_link(config, conditions, 5000, 5000, 6);
  EXPECT_EQ(result.duplicates, 0U);
  EXPECT_GT(result.max_retx, 0U);
}

// The SDUs that were not acknowledged come again from PDCP, so duplicates are expected here.
TEST(AmLink, Reestablishment) {
  Conditions conditions{.loss = 0.1, .duplicate = 0.05};
  conditions.reestablish = 0.01;
  EXPECT_GT(run_link(drb_config(), conditions, 20'000, 20'000, 7).reestablished, 10U);
}

// Random timers and thresholds.
TEST(AmLink, RandomConfigurations) {
  Random random(8);
  const auto pick = [&](uint32_t low, uint32_t high) {
    return std::uniform_int_distribution(low, high)(random);
  };
  for (uint32_t seed = 100; seed < 130 && !HasFailure(); ++seed) {
    RlcConfig config = seed % 2 == 0 ? srb_config() : drb_config();
    config.t_poll_retransmit_ms = static_cast<uint16_t>(pick(1, 60));
    config.poll_pdu = pick(0, 1) == 0 ? kInf16 : static_cast<uint16_t>(pick(1, 40));
    config.poll_byte = pick(0, 1) == 0 ? kInf32 : pick(1, 3000);
    config.max_retx_threshold = static_cast<uint8_t>(pick(1, 32));
    config.t_reassembly_ms = static_cast<uint16_t>(pick(0, 50));
    config.t_status_prohibit_ms = static_cast<uint16_t>(pick(0, 30));
    Conditions conditions{.loss = 0.01 * pick(0, 30),
                          .duplicate = 0.01 * pick(0, 20),
                          .max_delay_slots = pick(1, 30),
                          .max_block_bytes = pick(50, 2200),
                          .max_sdu_bytes = pick(8, 400)};
    conditions.window = 1U << pick(3, 13);
    SCOPED_TRACE(seed);
    EXPECT_EQ(run_link(config, conditions, 1500, 1500, seed).duplicates, 0U);
  }
}

}  // namespace
}  // namespace gstack::ran
