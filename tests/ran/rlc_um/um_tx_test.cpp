#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "tests/common/rt_guard/require.h"
#include "tests/ran/rlc_um/um_test_bench.h"

GSTACK_REQUIRE_RT_GUARD();

// Transmitting side. CheckedUm holds every step against TS 38.322 as well; the expected octets and
// values here are worked out by hand from TS 38.322 V17.4.0 and ran-protocols.md 3.4.
namespace gstack::ran {
namespace {

using Type = RlcStatus::Type;
using Values = std::vector<uint32_t>;

class UmTxWithSn : public testing::TestWithParam<int> {
 protected:
  uint8_t sn_bits() const { return static_cast<uint8_t>(GetParam()); }
  Bytes segment(const SegmentFields& fields, const Bytes& data) const {
    return umd(sn_bits(), fields, data);
  }
  size_t with_so() const { return sn_bits() == 6 ? 3 : 4; }  // header bytes
};
INSTANTIATE_TEST_SUITE_P(Bits, UmTxWithSn, testing::Values(6, 12));

TEST_P(UmTxWithSn, CompleteSduHasNoSn) {
  UmBench bench(um_config(sn_bits()));
  const Bytes a = bench.push(1), b = bench.push(40), c = bench.push(2000);
  EXPECT_EQ(bench.rlc().pending_bytes(bench.slot), 2041U + 3);
  EXPECT_EQ(bench.pull(2), with_data({0x00}, a));
  EXPECT_EQ(bench.pull(41), with_data({0x00}, b));
  EXPECT_EQ(bench.pull(), with_data({0x00}, c));
  EXPECT_EQ(bench.pull(), Bytes{});
  EXPECT_EQ(bench.rlc().pending_bytes(bench.slot), 0U);
  EXPECT_EQ(bench.state().tx_next, 0U);
}

TEST_P(UmTxWithSn, SegmentsHaveTheSnOfTheirSdu) {
  UmBench bench(um_config(sn_bits()));
  const Bytes a = bench.push(100), b = bench.push(20), c = bench.push(100);
  const size_t with_sn = with_so() - 2;
  EXPECT_EQ(bench.pull(with_sn + 40), segment({.sn = 0}, part(a, 0, 40)));
  EXPECT_EQ(bench.rlc().pending_bytes(bench.slot), 60U + with_so() + 21 + 101);
  EXPECT_EQ(bench.pull(with_so()), Bytes{}) << "no room for one byte behind the header";
  EXPECT_EQ(bench.pull(with_so() + 1), segment({.sn = 0, .so = 40}, part(a, 40, 41)));
  EXPECT_EQ(bench.pull(with_so() + 58), segment({.sn = 0, .so = 41}, part(a, 41, 99)));
  EXPECT_EQ(bench.state().tx_next, 0U);
  EXPECT_EQ(bench.pull(100), segment({.sn = 0, .so = 99, .last = true}, part(a, 99, 100)));
  EXPECT_EQ(bench.state().tx_next, 1U);
  EXPECT_EQ(bench.pull(100), umd(b)) << "it uses up no SN";
  EXPECT_EQ(bench.pull(100), segment({.sn = 1}, part(c, 0, 100 - with_sn)))
      << "one byte too little for all of it";
  EXPECT_EQ(bench.pull(100),
            segment({.sn = 1, .so = static_cast<uint32_t>(100 - with_sn), .last = true},
                    part(c, 100 - with_sn, 100)));
  EXPECT_EQ(bench.state().tx_next, 2U);
}

TEST_P(UmTxWithSn, SmallestRoom) {
  UmBench bench(um_config(sn_bits()));
  const Bytes a = bench.push(2);
  EXPECT_EQ(bench.pull(0), Bytes{});
  EXPECT_EQ(bench.pull(1), Bytes{});
  if (sn_bits() == 6) {
    EXPECT_EQ(bench.pull(2), segment({.sn = 0}, part(a, 0, 1)));
    EXPECT_EQ(bench.pull(4), segment({.sn = 0, .so = 1, .last = true}, part(a, 1, 2)));
  } else {
    EXPECT_EQ(bench.pull(2), Bytes{}) << "a header with SN and one byte are 3";
    EXPECT_EQ(bench.pull(3), umd(a));
  }
}

TEST_P(UmTxWithSn, SnWraps) {
  UmBench bench(um_config(sn_bits()));
  const uint32_t modulus = 1U << sn_bits();
  for (uint32_t i = 0; i < modulus + 3; ++i) {
    const Bytes sdu = bench.push(10);
    EXPECT_EQ(bench.pull(8), segment({.sn = i % modulus}, part(sdu, 0, 10 - with_so())));
    EXPECT_EQ(bench.pull().size(), 2 * with_so());
    if (i % 100 == 0) {
      bench.tick();
    }
  }
  EXPECT_EQ(bench.state().tx_next, 3U);
}

TEST(UmTx, HeadArrivalIsThatOfTheFirstSduNotSentCompletely) {
  UmBench bench(um_config(6));
  EXPECT_EQ(bench.rlc().head_arrival_us(), std::nullopt);
  const uint32_t first = bench.now_us;
  bench.push(50);
  bench.tick(3);
  const uint32_t second = bench.now_us;
  bench.push(50);
  bench.pull(23);
  EXPECT_EQ(bench.rlc().head_arrival_us(), first);
  bench.pull();
  EXPECT_EQ(bench.rlc().head_arrival_us(), second);
  bench.pull();
  EXPECT_EQ(bench.rlc().head_arrival_us(), std::nullopt);
}

// ran-protocols.md 3.4: sent or discarded. One report for all SDUs of a slot
TEST(UmTx, SentSdusAreReportedAsDelivered) {
  UmBench bench(um_config(6));
  for (int i = 0; i < 4; ++i) {
    bench.push(20);
  }
  bench.pull();
  bench.pull();
  bench.pull(10);
  EXPECT_EQ(bench.reports(Type::Delivered), Values{});
  bench.tick();
  EXPECT_EQ(bench.reports(Type::Delivered), (Values{101})) << "102 is sent in part only";
  bench.pull();
  bench.sink.status_faults.fail(2);  // the ring is full: Delivered and TxFill
  bench.tick();
  EXPECT_EQ(bench.reports(Type::Delivered), (Values{101}));
  bench.pull();
  bench.tick();
  EXPECT_EQ(bench.reports(Type::Delivered), (Values{101, 103}));
  bench.tick(5);
  EXPECT_EQ(bench.sink.statuses.size(), 4U) << "each of the two values twice";
  EXPECT_EQ(bench.sink.statuses.back().bearer.epoch, kUmBearer.epoch);
  EXPECT_TRUE(bench.sink.max_retx.empty());
}

TEST(UmTx, FillIsReportedWhenItHasChanged) {
  UmBench bench(um_config(6));
  bench.tick();
  EXPECT_EQ(bench.reports(Type::TxFill), Values{});
  bench.push(100);
  bench.push(50);
  bench.tick(2);
  EXPECT_EQ(bench.reports(Type::TxFill), (Values{150}));
  bench.pull(31);  // 30 bytes of data
  bench.sink.status_faults.fail(1);
  bench.tick(2);
  EXPECT_EQ(bench.reports(Type::TxFill), (Values{150, 120}));
  bench.pull();
  bench.pull();
  bench.tick(2);
  EXPECT_EQ(bench.reports(Type::TxFill), (Values{150, 120, 0}));
  // PDCP has counted this one, so it must hear that it is gone.
  bench.push(10);
  bench.pull();
  bench.tick(2);
  EXPECT_EQ(bench.reports(Type::TxFill), (Values{150, 120, 0, 0}));
}

// --- 5.4, discardTimer --------------------------------------------------------------------------

TEST(UmTx, DiscardsWhatHasWaitedTooLong) {
  UmBench bench(um_config(6));  // 75 ms
  bench.push(20);
  bench.push(30);
  bench.tick(10);
  const Bytes third = bench.push(40);
  bench.tick(140);
  EXPECT_EQ(bench.discard(), 0U) << "75 ms and not more";
  bench.now_us += 1;
  bench.sink.statuses.clear();
  EXPECT_EQ(bench.discard(), 2U);
  EXPECT_EQ(bench.reports(Type::Delivered), (Values{101})) << "at once";
  EXPECT_EQ(bench.discard(), 0U);
  EXPECT_EQ(bench.rlc().pending_bytes(bench.slot), 41U);
  bench.tick();
  EXPECT_EQ(bench.reports(Type::TxFill), (Values{40}));
  EXPECT_EQ(bench.pull(), umd(third));
  EXPECT_EQ(bench.state().tx_next, 0U) << "no SN is used up";
  bench.tick();
  EXPECT_EQ(bench.reports(Type::Delivered), (Values{101, 102}));
}

TEST(UmTx, DiscardLeavesNothingBehind) {
  UmBench bench(um_config(12));  // 100 ms
  bench.push(20);
  bench.push(30);
  bench.tick(201);
  EXPECT_EQ(bench.discard(), 2U);
  EXPECT_EQ(bench.rlc().pending_bytes(bench.slot), 0U);
  EXPECT_EQ(bench.rlc().head_arrival_us(), std::nullopt);
  EXPECT_EQ(bench.pull(), Bytes{});
  const Bytes next = bench.push(10);
  EXPECT_EQ(bench.pull(), umd(next));
}

// The SDU of which a part was sent stays, and what was discarded behind it is reported with it.
TEST(UmTx, AnSduThatIsBegunIsNotDiscarded) {
  UmBench bench(um_config(6));
  const Bytes first = bench.push(20);
  bench.push(30);
  bench.push(30);
  EXPECT_EQ(bench.pull(11), umd(6, {.sn = 0}, part(first, 0, 10)));
  bench.tick(151);
  EXPECT_EQ(bench.discard(), 2U);
  const Bytes last = bench.push(5);
  bench.tick();
  EXPECT_EQ(bench.reports(Type::Delivered), Values{});
  EXPECT_EQ(bench.reports(Type::TxFill).back(), 15U);
  EXPECT_EQ(bench.pull(), umd(6, {.sn = 0, .so = 10, .last = true}, part(first, 10, 20)));
  bench.tick();
  EXPECT_EQ(bench.reports(Type::Delivered), (Values{102}));
  EXPECT_EQ(bench.pull(), umd(last));
  bench.tick();
  EXPECT_EQ(bench.reports(Type::Delivered), (Values{102, 103}));
}

TEST(UmTx, DiscardedToTheEndBehindAnSduThatIsBegun) {
  UmBench bench(um_config(6));
  bench.push(20);
  bench.push(30);
  bench.pull(11);
  bench.tick(151);
  EXPECT_EQ(bench.discard(), 1U);
  bench.pull();
  EXPECT_EQ(bench.pull(), Bytes{});
  bench.tick();
  EXPECT_EQ(bench.reports(Type::Delivered), (Values{101}));
}

// ran-up writes the arrival, and its clock is read a little later than the one of the slot.
TEST(UmTx, AnSduOfTheFutureIsNotOld) {
  UmBench bench(um_config(6));
  bench.push(20);
  bench.now_us -= 100;
  EXPECT_EQ(bench.discard(), 0U);
}

TEST(UmTx, InfiniteDiscardTimer) {
  RlcConfig config = um_config(6);
  config.discard_ms = kInf16;
  UmBench bench(config);
  bench.push(20);
  bench.now_us += 2'000'000'000;
  EXPECT_EQ(bench.discard(), 0U);
}

TEST(UmTx, FullRingDelaysTheReportOfDiscardedSdus) {
  UmBench bench(um_config(6));
  bench.push(20);
  bench.tick(151);
  bench.sink.status_faults.fail(2);
  EXPECT_EQ(bench.discard(), 1U);
  bench.tick();
  EXPECT_EQ(bench.reports(Type::Delivered), Values{});
  bench.tick();
  EXPECT_EQ(bench.reports(Type::Delivered), (Values{100}));
}

// --- Life ---------------------------------------------------------------------------------------

TEST(UmTx, BuffersComeBack) {
  RlcConfig config = um_config(6);
  UmBench bench(config);
  TestPool data("data", 256, 8);
  const auto push = [&](uint32_t bytes) {
    BufferPtr block = data->try_acquire();
    ASSERT_TRUE(block);
    block.set_window(0, bytes);
    bench.rlc().push_sdu({.bearer = bench.bearer,
                          .sdu = block.release(),
                          .pdcp_sn = bench.next_pdcp_sn++,
                          .arrival_us = bench.now_us});
  };
  for (int i = 0; i < 8; ++i) {
    push(100);
  }
  EXPECT_EQ(data.free_blocks(), 0U);
  bench.pull();
  bench.pull();
  bench.pull(50);
  bench.tick();
  EXPECT_EQ(data.free_blocks(), 2U) << "sent";
  bench.tick(151);
  EXPECT_EQ(bench.discard(), 5U);
  bench.tick();
  EXPECT_EQ(data.free_blocks(), 7U) << "discarded";
  push(100);
  bench.reestablish(2);
  bench.tick();
  EXPECT_EQ(data.free_blocks(), 8U) << "re-established";
}

TEST(UmTx, Reestablishment) {
  UmBench bench(um_config(6));
  bench.push(30);
  bench.push(30);
  bench.push(30);
  bench.pull(11);
  bench.pull();
  bench.pull(11);
  EXPECT_EQ(bench.state().tx_next, 1U);
  bench.sink.statuses.clear();
  bench.reestablish(9);
  ASSERT_EQ(bench.reports(Type::Delivered), (Values{100}));
  EXPECT_EQ(bench.sink.statuses.back().bearer.epoch, kUmBearer.epoch) << "still of the old epoch";
  EXPECT_EQ(bench.pull(), Bytes{});
  EXPECT_EQ(bench.rlc().pending_bytes(bench.slot), 0U);
  bench.tick();
  EXPECT_EQ(bench.sink.statuses.size(), 1U);
  bench.next_pdcp_sn = 0;
  const Bytes sdu = bench.push(30);
  EXPECT_EQ(bench.pull(11), umd(6, {.sn = 0}, part(sdu, 0, 10)));
  bench.pull();
  bench.tick();
  EXPECT_EQ(bench.reports(Type::Delivered), (Values{100, 0}));
  EXPECT_EQ(bench.sink.statuses.back().bearer.epoch, 9);
}

TEST(UmTx, ReconfigurationKeepsTheData) {
  UmBench bench(um_config(6));
  bench.push(30);
  const Bytes second = bench.push(30);
  bench.pull(11);
  bench.tick(20);
  EXPECT_EQ(bench.discard(), 0U);
  RlcConfig config = um_config(6);
  config.discard_ms = 5;
  {
    const rt::RtScope scope;
    bench.rlc().reconfigure(config);
  }
  EXPECT_EQ(bench.discard(), 1U);
  EXPECT_EQ(bench.pull().size(), 23U);
  EXPECT_EQ(bench.pull(), Bytes{});
}

}  // namespace
}  // namespace gstack::ran
