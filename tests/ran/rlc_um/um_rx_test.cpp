#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <vector>

#include "tests/ran/rlc_um/um_test_bench.h"

// Receiving side. CheckedUm holds every step against TS 38.322 as well; the sequences and values
// here are worked out by hand from TS 38.322 V17.4.0 5.2.2.2 and 7.1.
namespace gstack::ran {
namespace {

using Sdus = std::vector<Bytes>;

// SDU number n of the peer
Bytes sdu_of(uint32_t n, size_t size = 20) {
  Bytes sdu(size);
  for (size_t i = 0; i < size; ++i) {
    sdu[i] = static_cast<uint8_t>(size_t{n} * 37 + i + i / 256);
  }
  return sdu;
}

constexpr int kExpiry = 70;  // slots of t-Reassembly, 35 ms

class UmRx : public testing::TestWithParam<int> {
 protected:
  uint8_t sn_bits() const { return static_cast<uint8_t>(GetParam()); }
  uint32_t window() const { return 1U << (sn_bits() - 1); }
  // Bytes [from, to) of SDU n
  Bytes segment(uint32_t n, size_t from, size_t to, size_t size = 20) const {
    return umd(sn_bits(),
               {.sn = n % (2 * window()), .so = static_cast<uint32_t>(from), .last = to == size},
               part(sdu_of(n, size), from, to));
  }
  Bytes first_half(uint32_t n) const { return segment(n, 0, 10); }
  Bytes second_half(uint32_t n) const { return segment(n, 10, 20); }
  void expect(uint32_t reassembly, uint32_t highest, std::optional<uint32_t> trigger) const {
    const UmAuditor::State state = bench.state();
    EXPECT_EQ(state.rx_next_reassembly, reassembly);
    EXPECT_EQ(state.rx_next_highest, highest);
    EXPECT_EQ(state.reassembly_running, trigger.has_value());
    if (trigger) {
      EXPECT_EQ(state.rx_timer_trigger, *trigger);
    }
  }

  UmBench bench{um_config(sn_bits())};
};
INSTANTIATE_TEST_SUITE_P(Bits, UmRx, testing::Values(6, 12));

TEST_P(UmRx, CompleteSduIsDeliveredAtOnceAndNotCopied) {
  bench.receive(umd(sdu_of(1)));
  bench.receive(umd(sdu_of(0, 1)));
  bench.receive(umd(sdu_of(1)));
  EXPECT_EQ(bench.delivered(), (Sdus{sdu_of(1), sdu_of(0, 1), sdu_of(1)}))
      << "without SN there is no order and no duplicate";
  EXPECT_EQ(bench.sink.sdus[0].bearer.lcid, kUmBearer.lcid);
  expect(0, 0, std::nullopt);
  EXPECT_EQ(bench.small.used_blocks(), 0U);
}

TEST_P(UmRx, SegmentsInAnyOrder) {
  std::vector<Bytes> parts = {segment(0, 0, 5), segment(0, 5, 9), segment(0, 9, 14),
                              segment(0, 14, 20)};
  std::vector<int> order = {0, 1, 2, 3};
  uint32_t n = 0;
  do {
    parts = {segment(n, 0, 5), segment(n, 5, 9), segment(n, 9, 14), segment(n, 14, 20)};
    for (const int i : order) {
      EXPECT_EQ(bench.sink.sdus.size(), n);
      bench.receive(parts[static_cast<size_t>(i)]);
    }
    ++n;
    ASSERT_EQ(bench.sink.sdus.size(), n);
    EXPECT_EQ(bench.sink.sdus.back().bytes, sdu_of(n - 1));
    expect(n, n, std::nullopt);
  } while (std::next_permutation(order.begin(), order.end()));
  EXPECT_EQ(n, 24U);
  EXPECT_EQ(bench.small.used_blocks(), 0U);
}

TEST_P(UmRx, SegmentsThatOverlapOrComeTwice) {
  bench.receive(segment(0, 4, 8));
  bench.receive(segment(0, 4, 8));
  bench.receive(segment(0, 12, 16));
  bench.receive(segment(0, 6, 13));
  bench.receive(segment(0, 0, 5));
  bench.receive(segment(0, 0, 15));
  EXPECT_TRUE(bench.sink.sdus.empty());
  bench.receive(segment(0, 2, 20));
  EXPECT_EQ(bench.delivered(), (Sdus{sdu_of(0)}));
  bench.receive(segment(0, 2, 20));
  bench.receive(first_half(0));
  EXPECT_EQ(bench.sink.sdus.size(), 1U);
  expect(1, 1, std::nullopt);
}

// Behind a gap, so the SDU is not before RX_Next_Reassembly.
TEST_P(UmRx, SegmentsOfADeliveredSduInTheWindow) {
  bench.receive(first_half(1));
  bench.receive(second_half(1));
  EXPECT_EQ(bench.sink.sdus.size(), 1U);
  bench.receive(first_half(1));
  bench.receive(second_half(1));
  EXPECT_EQ(bench.sink.sdus.size(), 1U);
  EXPECT_EQ(bench.small.used_blocks(), 0U);
  expect(0, 2, 2);
}

// --- t-Reassembly -------------------------------------------------------------------------------

TEST_P(UmRx, ReassemblyTimerGivesUpWhatIsMissing) {
  bench.receive(second_half(0));
  expect(0, 1, 1);
  bench.receive(first_half(2));
  expect(0, 3, 1);
  bench.tick(kExpiry - 1);
  expect(0, 3, 1);
  EXPECT_EQ(bench.small.used_blocks(), 2U);
  bench.tick();
  expect(1, 3, 3);  // runs again, for SN 1
  EXPECT_EQ(bench.small.used_blocks(), 1U) << "SN 0 is gone";
  bench.receive(first_half(0));
  EXPECT_EQ(bench.small.used_blocks(), 1U) << "too late";
  bench.receive(second_half(2));
  EXPECT_EQ(bench.delivered(), (Sdus{sdu_of(2)}));
  bench.tick(kExpiry - 1);
  expect(1, 3, 3);
  bench.tick();
  expect(3, 3, std::nullopt);
  bench.receive(first_half(1));
  expect(3, 3, std::nullopt);
  EXPECT_EQ(bench.small.used_blocks(), 0U);
}

// A first segment alone has no gap: its SDU may still be on its way, however long that takes.
TEST_P(UmRx, NoTimerWithoutAGap) {
  bench.receive(first_half(0));
  expect(0, 1, std::nullopt);
  bench.tick(3 * kExpiry);
  bench.receive(second_half(0));
  EXPECT_EQ(bench.delivered(), (Sdus{sdu_of(0)}));
}

TEST_P(UmRx, ReassemblyTimerStopsWhenTheGapIsFilled) {
  bench.receive(segment(0, 0, 5));
  bench.receive(segment(0, 10, 15));
  expect(0, 1, 1);
  bench.tick(20);
  bench.receive(segment(0, 5, 10));
  expect(0, 1, std::nullopt);
  bench.tick(20);
  bench.receive(first_half(2));  // 1 is missing
  expect(0, 3, 3);
  bench.receive(segment(0, 15, 20));
  expect(1, 3, 3);
  bench.receive(first_half(1));
  bench.receive(second_half(1));
  expect(2, 3, std::nullopt);
  bench.tick(3 * kExpiry);
  bench.receive(second_half(2));
  EXPECT_EQ(bench.delivered(), (Sdus{sdu_of(0), sdu_of(1), sdu_of(2)}));
}

// The timer that SN 0 has started must not give up SN 2, which came later.
TEST_P(UmRx, ReassemblyTimerStartsAgainForALaterGap) {
  bench.receive(second_half(0));
  bench.tick(30);
  bench.receive(second_half(1));
  bench.receive(first_half(0));
  expect(1, 2, 2);  // stopped for SN 0, started for SN 1
  bench.tick(kExpiry - 1);
  bench.receive(first_half(1));
  EXPECT_EQ(bench.sink.sdus.size(), 2U);
  expect(2, 2, std::nullopt);
}

TEST_P(UmRx, NewReassemblyTimeCountsFromTheNextStart) {
  bench.receive(second_half(0));
  RlcConfig config = um_config(sn_bits());
  config.t_reassembly_ms = 5;
  {
    const rt::RtScope scope;
    bench.rlc().reconfigure(config);
  }
  bench.tick(kExpiry - 1);
  expect(0, 1, 1);
  bench.tick();
  expect(1, 1, std::nullopt);
  bench.receive(second_half(1));
  bench.tick(9);
  expect(1, 2, 2);
  bench.tick();
  expect(2, 2, std::nullopt);
}

// --- Window -------------------------------------------------------------------------------------

TEST_P(UmRx, WindowEdges) {
  const uint32_t w = window();
  bench.receive(first_half(0));
  bench.receive(first_half(w - 1));
  expect(0, w, w);
  EXPECT_EQ(bench.small.used_blocks(), 2U) << "SN 0 is at the lower edge";
  bench.receive(first_half(w));
  expect(1, w + 1, w);
  EXPECT_EQ(bench.small.used_blocks(), 2U) << "and now outside";
  bench.receive(second_half(1));
  EXPECT_EQ(bench.small.used_blocks(), 3U) << "SN 1 is at the lower edge";
  // The SN before the edge is the one farthest ahead: 2 w means SDU 2 w, not SDU 0.
  bench.receive(first_half(2 * w));
  expect(w + 1, 1, 1);
  EXPECT_EQ(bench.small.used_blocks(), 1U);
  bench.receive(first_half(w + 1));
  bench.receive(second_half(w + 1));
  bench.receive(second_half(2 * w));
  EXPECT_EQ(bench.delivered(), (Sdus{sdu_of(w + 1), sdu_of(2 * w)}));
}

// When the lower edge passes SDUs that were delivered, RX_Next_Reassembly passes them, too.
TEST_P(UmRx, WindowMovesBehindDeliveredSdus) {
  const uint32_t w = window();
  for (const uint32_t n : {1U, 2U, 4U}) {
    bench.receive(first_half(n));
    bench.receive(second_half(n));
  }
  expect(0, 5, 2);
  bench.receive(first_half(w));  // lower edge 1
  expect(3, w + 1, w + 1);
  bench.receive(first_half(w + 2));  // lower edge 3
  expect(3, w + 3, w + 1);
  bench.receive(first_half(w + 3));  // lower edge 4
  expect(5, w + 4, w + 1);
  bench.receive(first_half(4));
  EXPECT_EQ(bench.sink.sdus.size(), 3U);
}

// An SDU a whole window ahead of one that was delivered, and that is still in the window
TEST_P(UmRx, SduOneWindowAheadOfADeliveredOne) {
  const uint32_t w = window();
  bench.receive(first_half(4));
  bench.receive(second_half(4));
  expect(0, 5, 5);
  bench.receive(first_half(w + 4));
  expect(5, w + 5, w + 5);
  bench.receive(second_half(w + 4));
  EXPECT_EQ(bench.delivered(), (Sdus{sdu_of(4), sdu_of(w + 4)}));
}

// Every SN goes around several times. Every fifth SDU loses a segment.
TEST_P(UmRx, SnWraps) {
  const uint32_t n_sdus = 5 * window();
  size_t lost = 0;
  for (uint32_t n = 0; n < n_sdus; ++n) {
    bench.receive(second_half(n));
    if (n % 5 == 4) {
      ++lost;
    } else {
      bench.receive(first_half(n));
      EXPECT_EQ(bench.sink.sdus.back().bytes, sdu_of(n));
    }
    bench.tick(4);
  }
  EXPECT_EQ(bench.sink.sdus.size(), n_sdus - lost);
  bench.tick(2 * kExpiry);  // the timer runs again for the last ones
  expect(n_sdus % (2 * window()), n_sdus % (2 * window()), std::nullopt);
  EXPECT_EQ(bench.small.used_blocks(), 0U);
}

// SDUs of the last turn must not look delivered in this one.
TEST_P(UmRx, FullWindowOfDeliveredSdus) {
  const uint32_t w = window();
  for (uint32_t turn = 0; turn < 3; ++turn) {
    for (uint32_t n = 1; n < w; ++n) {  // the first one is missing
      bench.receive(first_half(turn * w + n));
      bench.receive(second_half(turn * w + n));
    }
    EXPECT_EQ(bench.sink.sdus.size(), size_t{turn + 1} * (w - 1));
    const uint32_t start = turn * w % (2 * w);
    expect(start, (start + w) % (2 * w), (start + 2) % (2 * w));
    bench.receive(second_half(turn * w));
    bench.tick(kExpiry);
    expect((start + w) % (2 * w), (start + w) % (2 * w), std::nullopt);
  }
}

// --- What does not fit ---------------------------------------------------------------------------

TEST_P(UmRx, InvalidPdusAreIgnored) {
  bench.receive({});
  bench.receive({0x00});
  bench.receive({0x40});
  bench.receive(umd(sn_bits(), {.sn = 3, .so = 1}, {}));
  bench.receive(umd(sn_bits(), {.sn = 3, .so = 0xFFFF}, Bytes(1)));
  expect(0, 0, std::nullopt);
  // 5.6.1: no SDU has two lengths
  bench.receive(segment(0, 15, 20));
  bench.receive(umd(sn_bits(), {.sn = 0, .so = 15}, Bytes(5)));
  bench.receive(umd(sn_bits(), {.sn = 0, .so = 15}, Bytes(6)));
  bench.receive(umd(sn_bits(), {.sn = 0, .so = 10, .last = true}, Bytes(5)));
  bench.receive(umd(sn_bits(), {.sn = 0, .so = 10, .last = true}, Bytes(11)));
  bench.receive(segment(0, 0, 15));
  EXPECT_EQ(bench.delivered(), (Sdus{sdu_of(0)}));
}

TEST_P(UmRx, FullRingDropsTheSdu) {
  bench.sink.sdu_faults.fail(2);
  bench.receive(umd(sdu_of(7)));
  bench.receive(first_half(0));
  bench.receive(second_half(0));
  EXPECT_TRUE(bench.sink.sdus.empty());
  expect(1, 1, std::nullopt);
  EXPECT_EQ(bench.small.used_blocks(), 0U);
  bench.receive(second_half(0));
  EXPECT_TRUE(bench.sink.sdus.empty()) << "nothing comes a second time";
  bench.receive(umd(sdu_of(8)));
  EXPECT_EQ(bench.delivered(), (Sdus{sdu_of(8)}));
}

TEST_P(UmRx, LargeSdusMoveToALargeBlock) {
  constexpr size_t kSize = 9003;  // 9000 bytes and the PDCP header
  bench.receive(segment(0, 5000, kSize, kSize));
  EXPECT_EQ(bench.large.used_blocks(), 1U);
  bench.receive(segment(1, 0, 2000, kSize));
  EXPECT_EQ(bench.small.used_blocks(), 1U);
  bench.receive(segment(1, 2000, kSize, kSize));
  bench.receive(segment(0, 0, 5000, kSize));
  EXPECT_EQ(bench.delivered(), (Sdus{sdu_of(1, kSize), sdu_of(0, kSize)}));
  EXPECT_EQ(bench.small.used_blocks() + bench.large.used_blocks(), 0U);
  bench.receive(umd(sn_bits(), {.sn = 2, .so = 9340}, Bytes(5)));
  expect(2, 2, std::nullopt);  // longer than any block: as if it had been lost
}

TEST_P(UmRx, SeventeenRangesOfOneSdu) {
  constexpr size_t kSize = 100;
  for (size_t i = 0; i < 16; ++i) {
    bench.receive(segment(0, 2 + 4 * i, 4 + 4 * i, kSize));
  }
  bench.receive(segment(0, 98, kSize, kSize));  // counts as lost
  bench.receive(segment(0, 0, 66, kSize));
  bench.receive(segment(0, 66, 98, kSize));
  EXPECT_TRUE(bench.sink.sdus.empty());
  bench.receive(segment(0, 98, kSize, kSize));
  EXPECT_EQ(bench.delivered(), (Sdus{sdu_of(0, kSize)}));
}

// ran-protocols.md 3.4: the oldest SDU goes as if t-Reassembly had run out for it.
TEST(UmRxRoom, OfTooManySdusInPartsTheOldestGoes) {
  UmBench bench(um_config(12));
  const auto half = [](uint32_t n, bool first) {
    return umd(12, {.sn = n, .so = first ? 0U : 10U, .last = !first},
               first ? part(sdu_of(n), 0, 10) : part(sdu_of(n), 10, 20));
  };
  for (uint32_t n = 1; n <= 65; ++n) {
    if (n == 2) {
      bench.receive(half(n, true));  // delivered, so it is not one of the 64
    }
    bench.receive(half(n, false));
  }
  EXPECT_EQ(bench.sink.sdus.size(), 1U);
  EXPECT_EQ(bench.small.used_blocks(), 64U);
  EXPECT_EQ(bench.state().rx_next_reassembly, 0U);
  bench.receive(half(66, false));
  EXPECT_EQ(bench.small.used_blocks(), 64U);
  EXPECT_EQ(bench.state().rx_next_reassembly, 3U) << "1 is given up, 2 was delivered";
  bench.receive(half(1, true));
  bench.receive(half(0, true));
  EXPECT_EQ(bench.small.used_blocks(), 64U) << "before RX_Next_Reassembly";
  for (uint32_t n = 3; n <= 66; ++n) {
    bench.receive(half(n, true));
  }
  EXPECT_EQ(bench.sink.sdus.size(), 65U);
  EXPECT_EQ(bench.state().rx_next_reassembly, 67U);
}

TEST(UmRxRoom, ASegmentBeforeAllTheOthersFindsNoRoom) {
  UmBench bench(um_config(12));
  for (uint32_t n = 1; n <= 64; ++n) {
    bench.receive(umd(12, {.sn = n}, Bytes(10)));
  }
  bench.receive(umd(12, {.sn = 0}, Bytes(10)));
  EXPECT_EQ(bench.small.used_blocks(), 64U);
  bench.receive(umd(12, {.sn = 1, .so = 10, .last = true}, Bytes(10)));
  EXPECT_EQ(bench.sink.sdus.size(), 1U);
  bench.receive(umd(12, {.sn = 0}, Bytes(10)));
  bench.receive(umd(12, {.sn = 0, .so = 10, .last = true}, Bytes(10)));
  EXPECT_EQ(bench.sink.sdus.size(), 2U) << "0 was not given up";
}

// Two large blocks for the UE. SDUs before the new one with a large block make room, others do not.
TEST(UmRxRoom, TheOldestSduWithABlockThatFitsGoes) {
  UmBench bench(um_config(12), {.small_blocks = 8, .large_blocks = 4, .checked = false});
  const auto large = [](uint32_t n) { return umd(12, {.sn = n, .so = 3000}, Bytes(10)); };
  bench.receive(umd(12, {.sn = 0, .so = 5}, Bytes(10)));
  bench.receive(large(1));
  bench.receive(umd(12, {.sn = 2, .so = 5}, Bytes(10)));
  bench.receive(large(3));
  EXPECT_EQ(bench.small.used_blocks(), 2U);
  EXPECT_EQ(bench.large.used_blocks(), 2U);
  bench.receive(large(4));
  EXPECT_EQ(bench.small.used_blocks(), 1U) << "0 is before 1, so it goes, too";
  EXPECT_EQ(bench.large.used_blocks(), 2U);
  bench.receive(umd(12, {.sn = 1}, Bytes(3000)));
  EXPECT_EQ(bench.small.used_blocks(), 1U) << "1 is given up";
  bench.receive(umd(12, {.sn = 2}, Bytes(5)));
  bench.receive(umd(12, {.sn = 2, .so = 15, .last = true}, Bytes(5)));
  EXPECT_EQ(bench.sink.sdus.size(), 1U) << "2 has kept its part";
  bench.receive(large(2));  // delivered
  bench.receive(umd(12, {.sn = 3}, Bytes(3000)));
  bench.receive(umd(12, {.sn = 3, .so = 3010, .last = true}, Bytes(10)));
  EXPECT_EQ(bench.sink.sdus.size(), 2U);
}

TEST(UmRxRoom, TheOldestOf64GoesWhateverItsBlock) {
  UmBench bench(um_config(12));
  bench.receive(umd(12, {.sn = 0, .so = 3000}, Bytes(10)));
  for (uint32_t n = 1; n <= 64; ++n) {
    bench.receive(umd(12, {.sn = n}, Bytes(10)));
  }
  EXPECT_EQ(bench.large.used_blocks(), 0U);
  EXPECT_EQ(bench.small.used_blocks(), 64U);
  EXPECT_EQ(bench.state().rx_next_reassembly, 1U);
}

// SDUs with large blocks make no room for one that is small so far, and it gets no large block.
TEST(UmRxRoom, ALargeBlockIsNotForASmallSdu) {
  UmBench bench(um_config(12), {.small_blocks = 2, .large_blocks = 6, .checked = false});
  const BufferPtr a = bench.small->try_acquire();
  const BufferPtr b = bench.small->try_acquire();
  bench.receive(umd(12, {.sn = 0, .so = 3000, .last = true}, Bytes(10)));
  bench.receive(umd(12, {.sn = 1}, Bytes(10)));
  EXPECT_EQ(bench.large.used_blocks(), 1U);
  bench.receive(umd(12, {.sn = 0}, Bytes(3000)));
  ASSERT_EQ(bench.sink.sdus.size(), 1U);
  EXPECT_EQ(bench.sink.sdus[0].bytes.size(), 3010U);
}

// Another bearer of the UE has the large blocks. To give up SDUs with small ones would not help.
TEST(UmRxRoom, NoSduGoesForNothing) {
  UmBench bench(um_config(12), {.small_blocks = 8, .large_blocks = 4, .checked = false});
  IRlcEntity* const other =
      bench.factory.open({kUmBearer.ue, 6, kUmBearer.epoch}, um_config(12), bench.sink);
  const BufferPtr block = bench.air->try_acquire();
  for (uint32_t n = 0; n < 2; ++n) {
    const Bytes pdu = umd(12, {.sn = n, .so = 3000}, Bytes(10));
    std::copy(pdu.begin(), pdu.end(), block.bytes().begin());
    other->on_pdu(BufferView(block, 0, static_cast<uint32_t>(pdu.size())), bench.slot);
  }
  EXPECT_EQ(bench.large.used_blocks(), 2U) << "the share of the UE";
  bench.receive(umd(12, {.sn = 0}, Bytes(10)));
  bench.receive(umd(12, {.sn = 1}, Bytes(10)));
  bench.receive(umd(12, {.sn = 2, .so = 3000}, Bytes(10)));
  EXPECT_EQ(bench.small.used_blocks(), 2U);
  bench.receive(umd(12, {.sn = 0, .so = 10, .last = true}, Bytes(10)));
  bench.receive(umd(12, {.sn = 1, .so = 10, .last = true}, Bytes(10)));
  EXPECT_EQ(bench.sink.sdus.size(), 2U);
}

TEST(UmRxRoom, WithoutABlockASegmentIsLost) {
  UmBench bench(um_config(6), {.small_blocks = 2, .large_blocks = 2, .checked = false});
  const std::vector<BufferPtr> taken = [&] {
    std::vector<BufferPtr> blocks;
    for (TestPool* pool : {&bench.small, &bench.large}) {
      blocks.push_back((*pool)->try_acquire());
      blocks.push_back((*pool)->try_acquire());
    }
    return blocks;
  }();
  bench.receive(umd(6, {.sn = 5}, Bytes(10)));
  EXPECT_EQ(bench.sink.sdus.size(), 0U);
  bench.receive(umd(sdu_of(1)));
  EXPECT_EQ(bench.sink.sdus.size(), 1U) << "a complete SDU needs none";
}

TEST_P(UmRx, Reestablishment) {
  bench.receive(first_half(0));
  bench.receive(second_half(3));
  bench.receive(first_half(3));
  expect(0, 4, 4);
  bench.reestablish(2);
  expect(0, 0, std::nullopt);
  EXPECT_EQ(bench.small.used_blocks(), 0U);
  bench.tick(2 * kExpiry);
  bench.receive(second_half(0));
  EXPECT_EQ(bench.sink.sdus.size(), 1U) << "its first half was of the old epoch";
  bench.receive(first_half(0));
  bench.receive(first_half(3));
  bench.receive(second_half(3));
  EXPECT_EQ(bench.delivered(), (Sdus{sdu_of(3), sdu_of(0), sdu_of(3)}));
  EXPECT_EQ(bench.sink.sdus[0].bearer.epoch, kUmBearer.epoch);
  EXPECT_EQ(bench.sink.sdus[1].bearer.epoch, 2);
}

TEST(UmRxRoom, ARefusedSduTakesNoPlace) {
  UmBench bench(um_config(12));
  for (uint32_t n = 0; n < 64; ++n) {
    bench.receive(umd(12, {.sn = n, .so = 9340}, Bytes(5)));  // longer than any block
  }
  bench.receive(umd(12, {.sn = 100}, Bytes(10)));
  EXPECT_EQ(bench.state().rx_next_reassembly, 0U);
}

TEST(UmRxRoom, ALargeSduKeepsItsBlockWhenItsHeadComesLast) {
  UmBench bench(um_config(12));
  bench.receive(umd(12, {.sn = 0, .so = 2000, .last = true}, part(sdu_of(0, 3000), 2000, 3000)));
  bench.receive(umd(12, {.sn = 0}, part(sdu_of(0, 3000), 0, 2000)));
  EXPECT_EQ(bench.delivered(), (Sdus{sdu_of(0, 3000)}));
}

TEST(UmRxRoom, ASmallBlockHolds2304Bytes) {
  UmBench bench(um_config(12));
  bench.receive(umd(12, {.sn = 0, .so = 2303}, Bytes(1)));
  EXPECT_EQ(bench.small.used_blocks(), 1U);
  EXPECT_EQ(bench.large.used_blocks(), 0U);
  bench.receive(umd(12, {.sn = 1, .so = 2304}, Bytes(1)));
  EXPECT_EQ(bench.large.used_blocks(), 1U);
}

}  // namespace
}  // namespace gstack::ran
