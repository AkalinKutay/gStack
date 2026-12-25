#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <iostream>
#include <map>
#include <random>
#include <span>
#include <utility>
#include <vector>

#include "tests/common/rt_guard/require.h"
#include "tests/ran/rlc_um/um_test_bench.h"

GSTACK_REQUIRE_RT_GUARD();

// Two entities that talk to each other over transport blocks that get lost, overtake each other and
// come twice. CheckedUm holds every step of each end against TS 38.322. Apart from that the link
// knows what became of each transport block, and so which SDUs have to arrive.
namespace gstack::ran {
namespace {

using Random = std::mt19937;

struct Conditions {
  double loss = 0.1;       // of a transport block, after HARQ
  double duplicate = 0.0;  // the peer decoded it, but its ACK was lost
  uint32_t max_delay_slots = 12;
  uint32_t min_block_bytes = 40, max_block_bytes = 300;
  uint32_t min_sdu_bytes = 4, max_sdu_bytes = 200;
  double sdus_per_slot = 1.0;
  double sdu_refused = 0.0, status_refused = 0.0;
  double reestablish = 0.0;  // in a slot
};

class LinkEnd final : public IRlcSink {
 public:
  LinkEnd(const RlcConfig& config, const Conditions& conditions, uint32_t seed)
      : conditions_(conditions),
        random_(seed),
        data_("data", 2304, 2000),
        air_("air", 4096, 2),
        small_("small", 2304, 128),
        large_("large", 9344, 128),
        factory_({.entities = 1,
                  .um_entities = 1,
                  .am_window = 64,
                  .dl_sdus = 2000,
                  .assembly_blocks = 128,
                  .assembly_large_blocks = 128},
                 *small_, *large_),
        checked_(config, *this) {
    checked_.attach(factory_.open(bearer_, config, checked_));
  }

  // --- Transmitting side -----------------------------------------------------------------------

  struct Sent {
    std::vector<Bytes> pdus;
    std::vector<uint64_t> sdus;  // of each PDU
  };

  void push(SlotPoint slot) {
    const uint32_t size = std::uniform_int_distribution(conditions_.min_sdu_bytes,
                                                        conditions_.max_sdu_bytes)(random_);
    BufferPtr block = data_->try_acquire();
    ASSERT_TRUE(block);
    block.set_window(16, size);
    const std::span<uint8_t> bytes = block.bytes();
    for (size_t i = 0; i < size; ++i) {
      bytes[i] = byte_of_sdu(n_pushed_, i);
    }
    waiting_.push_back(n_pushed_);
    checked_.push_sdu({.bearer = bearer_,
                       .sdu = block.release(),
                       .pdcp_sn = static_cast<uint32_t>(n_pushed_ % 4096),
                       .arrival_us = now_us(slot)});
    ++n_pushed_;
  }
  void discard(SlotPoint slot) {
    const uint32_t n = checked_.discard_expired(now_us(slot));
    const auto first = waiting_.begin() + (begun_ ? 1 : 0);
    ASSERT_LE(n, waiting_.end() - first);
    waiting_.erase(first, first + n);
    n_discarded_ += n;
  }
  Sent fill_block(uint32_t bytes, SlotPoint slot) {
    Sent sent;
    const uint32_t pending = checked_.pending_bytes(slot);
    checked_.head_arrival_us();
    size_t used = 0;
    while (used < bytes) {
      Bytes pdu(bytes - used);
      const size_t size = checked_.pull_pdu(pdu, slot);
      if (size == 0) {
        break;
      }
      pdu.resize(size);
      used += size;
      sent.sdus.push_back(waiting_.front());
      begun_ = (pdu[0] & 0x40) != 0;  // SI: 00 and 10 have the last byte
      if (!begun_) {
        ++n_sent_;
        if ((pdu[0] & 0x80) != 0) {
          ++n_segmented_;
          expected_[waiting_.front()].segmented = true;
        }
        expected_[waiting_.front()].sent = true;
        waiting_.pop_front();
      }
      sent.pdus.push_back(std::move(pdu));
    }
    EXPECT_TRUE(bytes < pending || waiting_.empty()) << "pending_bytes() is enough for everything";
    return sent;
  }
  // What became of a transport block that this end has sent; copies: how often it arrived.
  void sent_block_arrived(const Sent& sent, int copies) {
    for (const uint64_t sdu : sent.sdus) {
      Expected& expected = expected_[sdu];
      expected.copies = std::min(expected.copies, copies);
    }
  }

  // --- Receiving side --------------------------------------------------------------------------

  void receive(const Bytes& pdu, SlotPoint slot) {
    BufferPtr block = air_->try_acquire();
    ASSERT_TRUE(block);
    std::copy(pdu.begin(), pdu.end(), block.bytes().begin());
    checked_.on_pdu(BufferView(block, 0, static_cast<uint32_t>(pdu.size())), slot);
  }

  bool on_sdu(const RlcRxSdu& sdu) noexcept override {
    if (chance(conditions_.sdu_refused)) {
      return false;
    }
    const BufferPtr data = BufferPtr::adopt(sdu.sdu);
    const std::span<const uint8_t> bytes = data.bytes();
    uint64_t number = 0;
    for (size_t i = 0; i < kNumberBytes; ++i) {
      number |= uint64_t{bytes[i]} << (8 * i);
    }
    ++received_[number];
    for (size_t i = 0; i < bytes.size(); ++i) {
      n_wrong_bytes_ += bytes[i] == byte_of_sdu(number, i) ? 0U : 1U;
    }
    return true;
  }
  bool on_status(const RlcStatus& status) noexcept override {
    if (chance(conditions_.status_refused)) {
      return false;
    }
    if (status.type == RlcStatus::Type::Delivered) {
      n_done_ += (status.value - n_done_ + 1) % 4096;
    }
    return true;
  }
  void on_max_retx(const BearerId&) noexcept override {}

  // --- Both ------------------------------------------------------------------------------------

  void tick(SlotPoint slot) { checked_.tick(slot); }
  // UM: PDCP sends nothing again.
  void reestablish(uint16_t epoch) {
    checked_.reestablish(epoch);
    bearer_.epoch = epoch;
    n_lost_ += waiting_.size();
    waiting_.clear();
    begun_ = false;
    n_done_ = n_pushed_;  // the new epoch goes on with this number
  }

  struct Expected {
    int copies = 2;
    bool sent = false, segmented = false;
  };
  const std::map<uint64_t, Expected>& expected() const { return expected_; }
  const std::map<uint64_t, int>& received() const { return received_; }
  size_t n_waiting() const { return waiting_.size(); }
  uint64_t n_pushed() const { return n_pushed_; }
  uint64_t n_sent() const { return n_sent_; }
  uint64_t n_segmented() const { return n_segmented_; }
  uint64_t n_discarded() const { return n_discarded_; }
  uint64_t n_lost() const { return n_lost_; }  // at a re-establishment, not sent completely
  uint64_t n_done() const { return n_done_; }  // the SDUs before it were reported as delivered
  uint64_t n_wrong_bytes() const { return n_wrong_bytes_; }
  uint64_t checks() const { return checked_.checks(); }
  bool chance(double p) { return p > 0 && std::uniform_real_distribution<>(0, 1)(random_) < p; }

 private:
  static constexpr size_t kNumberBytes = 4;
  static uint8_t byte_of_sdu(uint64_t number, size_t i) {
    return static_cast<uint8_t>(i < kNumberBytes ? number >> (8 * i) : number * 7 + i * 13);
  }
  static uint32_t now_us(SlotPoint slot) { return slot_index(slot) * 500; }

  const Conditions conditions_;
  Random random_;
  TestPool data_, air_, small_, large_;
  RlcFactory factory_;
  CheckedUm checked_;
  BearerId bearer_ = kUmBearer;

  std::deque<uint64_t> waiting_;  // numbers of the SDUs that were not sent completely
  bool begun_ = false;            // the first of them
  uint64_t n_pushed_ = 0, n_sent_ = 0, n_segmented_ = 0, n_discarded_ = 0, n_lost_ = 0, n_done_ = 0;
  std::map<uint64_t, Expected> expected_;
  std::map<uint64_t, int> received_;
  uint64_t n_wrong_bytes_ = 0;
};

struct Result {
  uint64_t checks = 0, sdus = 0, segmented = 0, discarded = 0, arrived = 0, wrong_bytes = 0;
  uint64_t reestablished = 0;
};

// exact: nothing but the loss of transport blocks may keep an SDU back. That holds as long as all
// segments of an SDU are there before t-Reassembly runs out and the window moves on.
Result run_link(const RlcConfig& config, const Conditions& conditions, uint64_t sdus, uint32_t seed,
                bool exact) {
  Random random(seed);
  const auto chance = [&](double p) { return std::uniform_real_distribution<>(0, 1)(random) < p; };
  LinkEnd a(config, conditions, seed + 1), b(config, conditions, seed + 2);
  struct Block {
    bool to_b;
    std::vector<Bytes> pdus;
  };
  std::multimap<int64_t, Block> air;  // by arrival
  uint16_t epoch = kUmBearer.epoch;
  Result result;

  const auto run_slot = [&](int64_t now, bool feed) {
    const SlotPoint slot = slot_point(now);
    // As in ran-protocols.md 2.1: PDUs, tick, SDUs, transport blocks
    for (auto it = air.begin(); it != air.end() && it->first <= now; it = air.erase(it)) {
      for (const Bytes& pdu : it->second.pdus) {
        (it->second.to_b ? b : a).receive(pdu, slot);
      }
    }
    for (LinkEnd* end : {&a, &b}) {
      end->tick(slot);
      end->discard(slot);
    }
    // Only when nothing is in the air: the test need not know then what was there.
    if (air.empty() && chance(conditions.reestablish)) {
      ++epoch;
      ++result.reestablished;
      a.reestablish(epoch);
      b.reestablish(epoch);
    }
    for (LinkEnd* end : {&a, &b}) {
      for (double n = feed && end->n_waiting() < 1000 ? conditions.sdus_per_slot : 0; chance(n);
           n -= 1) {
        end->push(slot);
      }
      const uint32_t bytes = std::uniform_int_distribution(conditions.min_block_bytes,
                                                           conditions.max_block_bytes)(random);
      LinkEnd::Sent sent = end->fill_block(bytes, slot);
      if (sent.pdus.empty()) {
        continue;
      }
      const int copies = chance(conditions.loss) ? 0 : chance(conditions.duplicate) ? 2 : 1;
      end->sent_block_arrived(sent, copies);
      for (int i = 0; i < copies; ++i) {
        const auto delay = std::uniform_int_distribution(1U, conditions.max_delay_slots)(random);
        air.emplace(now + delay, Block{end == &a, sent.pdus});
      }
    }
  };

  int64_t now = kSlotPointPeriod - 1000;
  while (std::min(a.n_pushed(), b.n_pushed()) < sdus && !testing::Test::HasFailure()) {
    run_slot(now++, true);
  }
  // Everything leaves, arrives or gets too old.
  while (a.n_waiting() + b.n_waiting() + air.size() != 0 && !testing::Test::HasFailure()) {
    run_slot(now++, false);
  }
  for (int i = 0; i < 200; ++i) {
    run_slot(now++, false);
  }

  for (const auto& [from, to] : {std::pair{&a, &b}, std::pair{&b, &a}}) {
    EXPECT_EQ(from->n_pushed(), from->n_sent() + from->n_discarded() + from->n_lost());
    EXPECT_EQ(from->n_done(), from->n_pushed()) << "PDCP gets every buffer back";
    result.checks += from->checks();
    result.sdus += from->n_pushed();
    result.segmented += from->n_segmented();
    result.discarded += from->n_discarded();
    result.arrived += to->received().size();
    result.wrong_bytes += to->n_wrong_bytes();
    if (!exact) {
      continue;
    }
    uint64_t differences = 0;
    for (const auto& [number, sdu] : from->expected()) {
      // A complete SDU has no SN, so RLC delivers it once more when its PDU comes twice.
      const int expected = !sdu.sent ? 0 : sdu.segmented ? std::min(sdu.copies, 1) : sdu.copies;
      const auto it = to->received().find(number);
      const int received = it == to->received().end() ? 0 : it->second;
      if (received != expected && ++differences < 5) {
        ADD_FAILURE() << "SDU " << number << " arrived " << received << " times instead of "
                      << expected;
      }
    }
    EXPECT_EQ(differences, 0U);
    EXPECT_LE(to->received().size(), from->expected().size());
  }
  std::cout << "checks " << result.checks << ", SDUs " << result.sdus << ", in segments "
            << result.segmented << ", discarded " << result.discarded << ", arrived "
            << result.arrived << '\n';
  return result;
}

TEST(UmLink, NothingIsLostWithoutLoss) {
  for (const uint8_t sn_bits : {uint8_t{6}, uint8_t{12}}) {
    const Conditions conditions{.loss = 0};
    const Result result = run_link(um_config(sn_bits), conditions, 100'000, sn_bits, true);
    EXPECT_EQ(result.arrived + result.discarded, result.sdus);
    EXPECT_EQ(result.wrong_bytes, 0U);
    // The SN has gone around: 64 and 4096
    EXPECT_GT(result.segmented, 60'000U);
  }
}

TEST(UmLink, OnlySdusOfLostBlocksAreMissing) {
  for (const uint8_t sn_bits : {uint8_t{6}, uint8_t{12}}) {
    const Conditions conditions{.loss = 0.1, .duplicate = 0.05};
    const Result result = run_link(um_config(sn_bits), conditions, 100'000, 10U + sn_bits, true);
    EXPECT_LT(result.arrived, result.sdus * 95 / 100);
    EXPECT_GT(result.arrived, result.sdus * 75 / 100);
    EXPECT_EQ(result.wrong_bytes, 0U);
  }
}

// 21 slots: three HARQ retransmissions (ran-protocols.md 2.4.1).
TEST(UmLink, SmallBlocksAndLargeSdus) {
  const Conditions conditions{.loss = 0.02,
                              .duplicate = 0.02,
                              .max_delay_slots = 21,
                              .min_block_bytes = 100,
                              .max_block_bytes = 400,
                              .min_sdu_bytes = 500,
                              .max_sdu_bytes = 1500,
                              .sdus_per_slot = 0.24};
  EXPECT_EQ(run_link(um_config(12), conditions, 20'000, 20, true).wrong_bytes, 0U);
}

// Twice as much as the link carries: the discardTimer keeps the queue short.
TEST(UmLink, Overload) {
  const Conditions conditions{.loss = 0.05, .sdus_per_slot = 3.0};
  const Result result = run_link(um_config(6), conditions, 50'000, 30, true);
  EXPECT_GT(result.discarded, result.sdus / 4);
  EXPECT_EQ(result.wrong_bytes, 0U);
}

TEST(UmLink, FullRings) {
  Conditions conditions{.loss = 0.05, .duplicate = 0.02};
  conditions.sdu_refused = 0.05;
  conditions.status_refused = 0.3;
  EXPECT_EQ(run_link(um_config(6), conditions, 20'000, 40, false).wrong_bytes, 0U);
}

TEST(UmLink, Reestablishment) {
  Conditions conditions{.loss = 0.1, .duplicate = 0.05, .sdus_per_slot = 0.2};
  conditions.reestablish = 0.05;
  const Result result = run_link(um_config(6), conditions, 20'000, 50, true);
  EXPECT_GT(result.reestablished, 100U);
  EXPECT_EQ(result.wrong_bytes, 0U);
}

// Delays far beyond t-Reassembly and the window. SDUs may be lost then, and with 6 bits segments of
// different SDUs may meet, as the standard has it; the entity has to do what the standard says.
TEST(UmLink, RandomConditions) {
  Random random(8);
  const auto pick = [&](uint32_t low, uint32_t high) {
    return std::uniform_int_distribution(low, high)(random);
  };
  for (uint32_t seed = 100; seed < 180 && !HasFailure(); ++seed) {
    RlcConfig config = um_config(seed % 2 == 0 ? 6 : 12);
    config.t_reassembly_ms = static_cast<uint16_t>(pick(0, 60));
    config.discard_ms = pick(0, 3) == 0 ? kInf16 : static_cast<uint16_t>(pick(1, 100));
    Conditions conditions{.loss = 0.01 * pick(0, 60),
                          .duplicate = 0.01 * pick(0, 30),
                          .max_delay_slots = pick(1, 200),
                          .min_block_bytes = pick(0, 20),
                          .max_block_bytes = pick(100, 1000),
                          .max_sdu_bytes = pick(8, 1500),
                          .sdus_per_slot = 0.1 * pick(1, 9)};
    conditions.sdu_refused = 0.01 * pick(0, 5);
    conditions.status_refused = 0.01 * pick(0, 20);
    SCOPED_TRACE(seed);
    run_link(config, conditions, 1500, seed, false);
  }
}

}  // namespace
}  // namespace gstack::ran
