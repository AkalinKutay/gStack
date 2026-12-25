#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <numeric>
#include <utility>
#include <vector>

#include "tests/ran/rlc/am_test_bench.h"

// Receiving side. The auditor checks every step as well; the expected octets and times here are
// worked out by hand from TS 38.322 V17.4.0.
namespace gstack::ran {
namespace {

Bytes sdu(size_t size, uint8_t first = 0) {
  Bytes bytes(size);
  std::iota(bytes.begin(), bytes.end(), first);
  return bytes;
}

std::vector<Bytes> delivered(const AmBench& bench) {
  std::vector<Bytes> sdus;
  for (const fakes::FakeRlcSink::Sdu& entry : bench.sink.sdus) {
    EXPECT_EQ(entry.bearer.lcid, bench.bearer.lcid);
    EXPECT_EQ(entry.bearer.epoch, bench.bearer.epoch);
    sdus.push_back(entry.bytes);
  }
  return sdus;
}

TEST(AmRx, DeliversWholeSdusAtOnceInAnyOrder) {
  AmBench bench(drb_config());
  bench.receive(amd(18, {.sn = 2}, sdu(5, 20)));
  bench.receive(amd(18, {.sn = 0}, sdu(6, 0)));
  bench.receive(amd(18, {.sn = 1}, sdu(7, 10)));
  EXPECT_EQ(delivered(bench), (std::vector<Bytes>{sdu(5, 20), sdu(6, 0), sdu(7, 10)}));
  EXPECT_EQ(bench.pull(), Bytes{}) << "nobody has asked for a STATUS PDU";
}

TEST(AmRx, WholeSduIsNotCopied) {
  AmBench bench(drb_config(), {.audited = false});
  struct Sink final : IRlcSink {
    bool on_sdu(const RlcRxSdu& sdu) noexcept override {
      ref = sdu.sdu;
      return true;
    }
    bool on_status(const RlcStatus&) noexcept override { return true; }
    void on_max_retx(const BearerId&) noexcept override {}
    BufferRef ref{};
  } sink;
  IRlcEntity* const rlc = bench.factory.open(kBearer, drb_config(), sink);
  const BufferPtr buffer = bench.ran.buffer(amd(18, {.sn = 0}, sdu(5)));
  rlc->on_pdu(BufferView(buffer, 0, 8), bench.slot);
  const BufferPtr held = BufferPtr::adopt(sink.ref);
  EXPECT_EQ(held.bytes().data(), buffer.bytes().data() + 3);
  EXPECT_EQ(held.bytes().size(), 5U);
}

TEST(AmRx, PutsSegmentsTogetherInAnyOrder) {
  const Bytes whole = sdu(200);
  struct Segment {
    uint32_t from, to;
  };
  const std::vector<std::vector<Segment>> orders = {
      {{0, 50}, {50, 120}, {120, 200}},
      {{120, 200}, {50, 120}, {0, 50}},
      {{50, 120}, {120, 200}, {0, 50}},
      {{0, 50}, {120, 200}, {50, 120}},
      {{100, 200}, {0, 60}, {40, 110}},                    // overlap on both sides
      {{10, 20}, {30, 40}, {50, 60}, {0, 55}, {52, 200}},  // swallows ranges
  };
  for (const uint8_t sn_bits : {uint8_t{12}, uint8_t{18}}) {
    AmBench bench(sn_bits == 12 ? srb_config() : drb_config());
    uint32_t sn = 0;
    for (const std::vector<Segment>& order : orders) {
      for (size_t i = 0; i < order.size(); ++i) {
        EXPECT_EQ(bench.sink.sdus.size(), sn);
        bench.receive(amd(sn_bits, {.sn = sn, .so = order[i].from, .last = order[i].to == 200},
                          part(whole, order[i].from, order[i].to)));
      }
      ++sn;
      ASSERT_EQ(bench.sink.sdus.size(), sn);
      EXPECT_EQ(bench.sink.sdus.back().bytes, whole);
    }
    EXPECT_EQ(bench.small.free_blocks(), 128U);
  }
}

TEST(AmRx, LargeSdusMoveToALargeBlock) {
  AmBench bench(drb_config());
  const Bytes whole = sdu(9007);
  for (const auto& [from, to] : {std::pair<uint32_t, uint32_t>{0, 2000},
                                 {2100, 2304},
                                 {2304, 2305},
                                 {5000, 9007},
                                 {2000, 5000}}) {
    bench.receive(amd(18, {.sn = 0, .so = from, .last = to == 9007}, part(whole, from, to)));
  }
  EXPECT_EQ(delivered(bench), (std::vector<Bytes>{whole}));
  EXPECT_EQ(bench.small.free_blocks(), 128U);
  EXPECT_EQ(bench.large.free_blocks(), 128U);
  // No block is that long.
  bench.receive(amd(18, {.sn = 1, .so = 9340, .last = false}, sdu(5)));
  EXPECT_EQ(bench.auditor->pending_bytes(bench.slot), 0U);
}

TEST(AmRx, DuplicatesAreDiscardedAndTheirPollIsAnswered) {
  AmBench bench(srb_config());
  bench.receive(amd(12, {.sn = 0}, sdu(5)));
  bench.receive(amd(12, {.sn = 1, .last = false}, sdu(5)));
  bench.receive(amd(12, {.sn = 0}, sdu(5)));
  bench.receive(amd(12, {.sn = 1, .last = false}, sdu(4)));
  EXPECT_EQ(bench.sink.sdus.size(), 1U);
  EXPECT_EQ(bench.pull(), Bytes{});
  bench.receive(amd(12, {.sn = 1, .poll = true, .last = false}, sdu(4)));
  EXPECT_EQ(bench.pull(), status(12, 1));
  bench.receive(amd(12, {.sn = 0, .poll = true}, sdu(5)));
  EXPECT_EQ(bench.pull(), status(12, 1));
}

TEST(AmRx, OutsideOfTheWindow) {
  AmBench bench(srb_config());
  bench.receive(amd(12, {.sn = 2048}, sdu(5)));
  bench.receive(amd(12, {.sn = 4095}, sdu(5)));
  EXPECT_TRUE(bench.sink.sdus.empty());
  bench.receive(amd(12, {.sn = 2047}, sdu(5)));
  EXPECT_EQ(bench.sink.sdus.size(), 1U);
  bench.receive(amd(12, {.sn = 2048, .poll = true}, sdu(5)));
  EXPECT_EQ(bench.pull(), status(12, 0));
}

TEST(AmRx, ReassemblyTimerReportsTheGap) {
  AmBench bench(drb_config());
  bench.receive(amd(18, {.sn = 0}, sdu(5)));
  bench.receive(amd(18, {.sn = 3}, sdu(5)));  // t-Reassembly starts, RX_Next_Status_Trigger = 4
  bench.tick(20);
  bench.receive(amd(18, {.sn = 5}, sdu(5)));
  bench.receive(amd(18, {.sn = 6, .last = false}, sdu(5)));
  bench.tick(49);
  EXPECT_EQ(bench.pull(), Bytes{});
  bench.tick();  // 35 ms
  // RX_Highest_Status = 4; the timer starts again for the rest.
  EXPECT_EQ(bench.rlc().pending_bytes(bench.slot), 3U + 4);
  EXPECT_EQ(bench.pull(), status(18, 4, {{.sn = 1, .range = 2}}));
  bench.tick(70);
  EXPECT_EQ(bench.pull(),
            status(18, 7,
                   {{.sn = 1, .range = 2}, {.sn = 4}, {.sn = 6, .so_start = 5, .so_end = 0xFFFF}}));
}

TEST(AmRx, ReassemblyTimerStopsWhenTheGapIsFilled) {
  AmBench bench(drb_config());
  bench.receive(amd(18, {.sn = 1}, sdu(5)));
  bench.tick(30);
  bench.receive(amd(18, {.sn = 0}, sdu(5)));
  bench.tick(100);
  EXPECT_EQ(bench.pull(), Bytes{});
  // A gap inside an SDU, before the last byte that has come
  bench.receive(amd(18, {.sn = 2, .so = 10, .last = false}, sdu(5)));
  bench.tick(30);
  bench.receive(amd(18, {.sn = 2, .last = false}, sdu(10)));
  bench.tick(100);
  EXPECT_EQ(bench.pull(), Bytes{});
  bench.receive(amd(18, {.sn = 2, .so = 20, .last = false}, sdu(5)));
  bench.tick(70);
  EXPECT_EQ(bench.pull(), status(18, 3,
                                 {{.sn = 2, .so_start = 15, .so_end = 19},
                                  {.sn = 2, .so_start = 25, .so_end = 0xFFFF}}));
}

TEST(AmRx, PollWaitsForTheSdusBeforeIt) {  // 5.3.4, note 1
  AmBench bench(srb_config());
  bench.receive(amd(12, {.sn = 1, .poll = true}, sdu(5)));
  EXPECT_EQ(bench.pull(), Bytes{});
  bench.receive(amd(12, {.sn = 0}, sdu(5)));
  EXPECT_EQ(bench.pull(), status(12, 2));
  EXPECT_EQ(bench.pull(), Bytes{});
  // Or for t-Reassembly
  bench.receive(amd(12, {.sn = 4, .poll = true}, sdu(5)));
  bench.tick(69);
  EXPECT_EQ(bench.pull(), Bytes{});
  bench.tick();
  EXPECT_EQ(bench.pull(), status(12, 5, {{.sn = 2, .range = 2}}));
  EXPECT_EQ(bench.pull(), Bytes{});
}

// 32 polls wait. One more takes the place of the last one but keeps the higher SN of the two: the
// report for it answers both, that for the lower one does not.
TEST(AmRx, OfTooManyPollsTheHighestStays) {
  AmBench bench(drb_config());
  for (uint32_t sn = 1; sn <= 31; ++sn) {
    bench.receive(amd(18, {.sn = sn, .poll = true}, sdu(5)));
  }
  bench.receive(amd(18, {.sn = 41, .poll = true}, sdu(5)));
  bench.receive(amd(18, {.sn = 35, .poll = true}, sdu(5)));
  EXPECT_EQ(bench.pull(), Bytes{});
  bench.receive(amd(18, {.sn = 0}, sdu(5)));
  EXPECT_EQ(bench.pull(), status(18, 32)) << "for the polls up to 31";
  bench.tick(20);  // t-StatusProhibit
  for (const uint32_t sn : {32U, 33U, 34U, 36U, 37U, 38U, 39U}) {
    bench.receive(amd(18, {.sn = sn}, sdu(5)));
  }
  EXPECT_EQ(bench.pull(), Bytes{});
  bench.receive(amd(18, {.sn = 40}, sdu(5)));
  EXPECT_EQ(bench.pull(), status(18, 42)) << "for the poll of 41";
}

TEST(AmRx, StatusProhibit) {
  AmBench bench(drb_config());
  bench.receive(amd(18, {.sn = 0, .poll = true}, sdu(5)));
  EXPECT_EQ(bench.pull(), status(18, 1));
  bench.receive(amd(18, {.sn = 1, .poll = true}, sdu(5)));
  bench.receive(amd(18, {.sn = 2, .poll = true}, sdu(5)));
  EXPECT_EQ(bench.rlc().pending_bytes(bench.slot), 0U);
  bench.tick(19);
  EXPECT_EQ(bench.pull(), Bytes{});
  bench.tick();  // 10 ms
  EXPECT_EQ(bench.pull(), status(18, 3)) << "a single one for both polls";
  bench.tick(40);
  EXPECT_EQ(bench.pull(), Bytes{});
}

TEST(AmRx, ControlPduGoesFirst) {
  AmBench bench(drb_config());
  bench.push(20);
  bench.receive(amd(18, {.sn = 0, .poll = true}, sdu(5)));
  EXPECT_EQ(bench.rlc().pending_bytes(bench.slot), 3U + 23);
  EXPECT_EQ(bench.pull(2), Bytes{});
  EXPECT_EQ(bench.pull(3), status(18, 1));
  EXPECT_EQ(bench.pull().size(), 23U);
}

TEST(AmRx, StatusPduIsCutToItsRoom) {
  AmBench bench(srb_config());
  for (const uint32_t sn : {1U, 3U, 5U, 7U}) {
    bench.receive(amd(12, {.sn = sn}, sdu(5)));
  }
  bench.receive(amd(12, {.sn = 4, .so = 10, .last = false}, sdu(5)));  // 0-9 and from 15 on
  bench.tick(140);  // t-Reassembly for SN 0, then for the others
  const auto report = [&](size_t room) {
    // A duplicate with a poll asks again.
    bench.receive(amd(12, {.sn = 7, .poll = true}, sdu(5)));
    return bench.pull(room);
  };
  EXPECT_EQ(report(3), status(12, 0));
  EXPECT_EQ(report(4), status(12, 0));
  EXPECT_EQ(report(5), status(12, 2, {{.sn = 0}}));
  EXPECT_EQ(report(7), status(12, 4, {{.sn = 0}, {.sn = 2}}));
  EXPECT_EQ(report(12), status(12, 4, {{.sn = 0}, {.sn = 2}}));
  // 4 is in it with one of its two gaps, so the next one that is not in it is 6.
  EXPECT_EQ(report(13),
            status(12, 6, {{.sn = 0}, {.sn = 2}, {.sn = 4, .so_start = 0, .so_end = 9}}));
  EXPECT_EQ(report(100), status(12, 8,
                                {{.sn = 0},
                                 {.sn = 2},
                                 {.sn = 4, .so_start = 0, .so_end = 9},
                                 {.sn = 4, .so_start = 15, .so_end = 0xFFFF},
                                 {.sn = 6}}));
}

TEST(AmRx, LongGapsNeedSeveralRanges) {
  AmBench bench(drb_config());
  bench.receive(amd(18, {.sn = 513}, sdu(5)));
  bench.receive(amd(18, {.sn = 511}, sdu(5)));
  bench.tick(70);
  EXPECT_EQ(bench.pull(),
            status(18, 514,
                   {{.sn = 0, .range = 255}, {.sn = 255, .range = 255}, {.sn = 510}, {.sn = 512}}));
}

// Every other SDU is missing. A STATUS PDU has at most 2048 bytes, and the next one goes on.
TEST(AmRx, LongestStatusPdu) {
  AmBench bench(srb_config());
  for (uint32_t sn = 2047; sn < 2048; sn -= 2) {
    bench.receive(amd(12, {.sn = sn}, sdu(1)));
  }
  bench.tick(70);
  EXPECT_EQ(bench.rlc().pending_bytes(bench.slot), 3U + 1022 * 2);
  const Bytes report = bench.pull();
  EXPECT_EQ(report.size(), 3U + 1022 * 2);
  EXPECT_EQ(part(report, 0, 2), Bytes({0x07, 0xFC})) << "ACK_SN 2044";
  for (uint32_t sn = 0; sn < 2044; sn += 2) {
    bench.receive(amd(12, {.sn = sn, .poll = sn == 2042}, sdu(1)));
  }
  EXPECT_EQ(bench.pull(), status(12, 2048, {{.sn = 2044}, {.sn = 2046}}));
}

TEST(AmRx, SnWraps) {
  for (const uint8_t sn_bits : {uint8_t{12}, uint8_t{18}}) {
    AmBench bench(sn_bits == 12 ? srb_config() : drb_config());
    const uint32_t modulus = 1U << sn_bits;
    const Bytes data = sdu(1);
    for (uint32_t sn = 0; sn < modulus - 2; ++sn) {
      bench.receive(amd(sn_bits, {.sn = sn}, data));
      bench.sink.sdus.clear();
    }
    bench.receive(amd(sn_bits, {.sn = 1}, sdu(3)));
    bench.receive(amd(sn_bits, {.sn = modulus - 1}, sdu(2)));
    EXPECT_EQ(delivered(bench), (std::vector<Bytes>{sdu(3), sdu(2)}));
    bench.tick(70);
    EXPECT_EQ(bench.pull(), status(sn_bits, 2, {{.sn = modulus - 2}, {.sn = 0}}));
    bench.tick(40);
    bench.receive(amd(sn_bits, {.sn = modulus - 2}, data));
    bench.receive(amd(sn_bits, {.sn = 0, .poll = true}, data));
    EXPECT_EQ(bench.pull(), status(sn_bits, 2));
  }
}

// The whole window but its first SDU: the search for the next missing SDU goes once around.
TEST(AmRx, FullWindow) {
  AmBench bench(srb_config());
  for (uint32_t sn = 1; sn < 2048; ++sn) {
    bench.receive(amd(12, {.sn = sn}, sdu(1)));
  }
  bench.receive(amd(12, {.sn = 0, .poll = true}, sdu(1)));
  EXPECT_EQ(bench.pull(), status(12, 2048));
  bench.receive(amd(12, {.sn = 4095}, sdu(1)));
  EXPECT_EQ(bench.sink.sdus.size(), 2049U);
}

TEST(AmRx, InvalidPdusAreIgnored) {
  AmBench bench(srb_config());
  bench.receive(amd(12, {.sn = 0, .so = 10}, sdu(10)));  // the SDU has 20 bytes
  const auto nothing = [&](const Bytes& pdu, const char* why) {
    bench.receive(pdu);
    EXPECT_TRUE(bench.sink.sdus.empty()) << why;
    EXPECT_EQ(bench.pull(), Bytes{}) << why;
  };
  nothing({}, "empty");
  nothing({0x80}, "cut off");
  nothing({0xC0, 0x01}, "without data");
  nothing({0xE0, 0x01, 0x00, 0x00, 0x01}, "a last segment at 0");
  nothing(amd(12, {.sn = 0, .poll = true, .so = 15}, sdu(6)), "a last segment that ends behind 20");
  nothing(amd(12, {.sn = 0, .poll = true, .so = 5}, sdu(5)), "a last segment that ends before 20");
  nothing(amd(12, {.sn = 0, .poll = true, .so = 5, .last = false}, sdu(15)),
          "a middle one at the end");
  bench.receive(amd(12, {.sn = 0, .last = false}, sdu(10)));
  EXPECT_EQ(bench.sink.sdus.size(), 1U);
}

// interfaces.h: on_sdu() returns false. Nothing acknowledges the SDU, and it comes again.
TEST(AmRx, FullRingCountsAsNotReceived) {
  AmBench bench(srb_config());
  bench.sink.sdu_faults.fail(1);
  bench.receive(amd(12, {.sn = 0, .poll = true}, sdu(20)));
  EXPECT_EQ(bench.pull(), status(12, 0)) << "the poll is answered, the SDU not acknowledged";
  bench.receive(amd(12, {.sn = 0, .poll = true}, sdu(20)));
  EXPECT_EQ(bench.pull(), status(12, 1));

  // The same with the segment that completes an SDU
  bench.receive(amd(12, {.sn = 1, .last = false}, sdu(10)));
  bench.sink.sdu_faults.fail(1);
  bench.receive(amd(12, {.sn = 1, .so = 10}, sdu(10, 10)));
  bench.receive(amd(12, {.sn = 2}, sdu(3)));
  bench.tick(70);
  EXPECT_EQ(bench.pull(), status(12, 3, {{.sn = 1, .so_start = 10, .so_end = 0xFFFF}}));
  bench.receive(amd(12, {.sn = 1, .poll = true, .so = 10}, sdu(10, 10)));
  EXPECT_EQ(bench.pull(), status(12, 3));
  EXPECT_EQ(delivered(bench), (std::vector<Bytes>{sdu(20), sdu(3), sdu(20)}));
}

TEST(AmRx, WithoutABlockASegmentCountsAsNotReceived) {
  AmBench bench(srb_config(), {.small_blocks = 2, .large_blocks = 1, .audited = false});
  // Taken by other bearers
  BufferPtr a = bench.small->try_acquire();
  const BufferPtr b = bench.small->try_acquire();
  bench.receive(amd(12, {.sn = 0, .poll = true, .last = false}, sdu(10)));
  EXPECT_EQ(bench.large.used_blocks(), 0U) << "not for an SDU that is small so far";
  EXPECT_EQ(bench.pull(), status(12, 0));
  bench.tick(200);
  EXPECT_EQ(bench.pull(), Bytes{});
  a.reset();
  bench.receive(amd(12, {.sn = 0, .last = false}, sdu(10)));
  bench.receive(amd(12, {.sn = 0, .so = 10}, sdu(10, 10)));
  EXPECT_EQ(delivered(bench), (std::vector<Bytes>{sdu(20)}));
}

// With the window blocked at SN 0, its SDU gets the block of the last one.
TEST(AmRx, TheFirstSduGetsTheBlockOfTheLastOne) {
  AmBench bench(srb_config(), {.small_blocks = 4, .large_blocks = 1, .audited = false});
  const BufferPtr taken = bench.large->try_acquire();
  bench.receive(amd(12, {.sn = 1, .last = false}, sdu(10)));
  bench.receive(amd(12, {.sn = 2, .last = false}, sdu(10)));
  bench.receive(amd(12, {.sn = 3, .last = false}, sdu(10)));  // no block: ignored
  bench.receive(amd(12, {.sn = 0, .last = false}, sdu(10)));  // 2 is given up
  bench.tick(140);
  EXPECT_EQ(bench.pull(), status(12, 3,
                                 {{.sn = 0, .so_start = 10, .so_end = 0xFFFF},
                                  {.sn = 1, .so_start = 10, .so_end = 0xFFFF},
                                  {.sn = 2}}));
  bench.receive(amd(12, {.sn = 0, .so = 10}, sdu(10, 10)));
  bench.receive(amd(12, {.sn = 1, .so = 10}, sdu(10, 10)));
  bench.receive(amd(12, {.sn = 2, .poll = true}, sdu(20)));
  EXPECT_EQ(bench.pull(), status(12, 3));
  EXPECT_EQ(bench.sink.sdus.size(), 3U);
}

TEST(AmRx, ALargeBlockMakesNoRoomForASmallSdu) {
  AmBench bench(srb_config(), {.small_blocks = 4, .large_blocks = 2, .audited = false});
  bench.receive(amd(12, {.sn = 1, .last = false}, sdu(10)));
  bench.receive(amd(12, {.sn = 2, .last = false}, sdu(10)));
  bench.receive(amd(12, {.sn = 3, .so = 3000}, sdu(10, 3000 % 256)));
  bench.receive(amd(12, {.sn = 0, .last = false}, sdu(10)));  // 2 is given up, not 3
  EXPECT_EQ(bench.small.used_blocks(), 2U);
  EXPECT_EQ(bench.large.used_blocks(), 1U);
  bench.receive(amd(12, {.sn = 3, .last = false}, sdu(3000)));
  bench.receive(amd(12, {.sn = 1, .so = 10}, sdu(10, 10)));
  bench.receive(amd(12, {.sn = 2, .so = 10}, sdu(10, 10)));
  EXPECT_EQ(delivered(bench), (std::vector<Bytes>{sdu(3010), sdu(20)}));
}

TEST(AmRx, SixtyFourSdusInParts) {
  AmBench bench(drb_config());
  for (uint32_t sn = 1; sn <= 70; ++sn) {
    bench.receive(amd(18, {.sn = sn, .last = false}, sdu(10)));  // 65 to 70 find no room
  }
  // The peer may ask with an SDU that finds no room, and must hear what is missing.
  bench.receive(amd(18, {.sn = 70, .poll = true, .last = false}, sdu(10)));
  EXPECT_EQ(bench.pull(), status(18, 0));
  bench.receive(amd(18, {.sn = 0, .last = false}, sdu(10)));  // 64 is given up
  bench.tick(140);
  Bytes report = bench.pull();
  EXPECT_EQ(report.size(), 3U + 64 * 7 + 3);
  EXPECT_EQ(Bytes(report.end() - 3, report.end()), Bytes({0x00, 0x10, 0x00})) << "NACK_SN 64";
  for (uint32_t sn = 0; sn <= 70; ++sn) {
    bench.receive(amd(18, {.sn = sn, .poll = sn == 70, .so = sn < 64 ? 10U : 0U},
                      sn < 64 ? sdu(10, 10) : sdu(20)));
  }
  bench.tick(20);
  EXPECT_EQ(bench.pull(), status(18, 71));
  EXPECT_EQ(bench.sink.sdus.size(), 71U);
}

// MAC asks for the size of a report before it sends it. In between, the last SDU is given up for
// one that turns out to be too long for any block.
TEST(AmRx, GivenUpSduChangesTheSizeOfTheReport) {
  AmBench bench(drb_config());
  for (uint32_t sn = 1; sn <= 64; ++sn) {
    bench.receive(amd(18, {.sn = sn, .last = false}, sdu(10)));
  }
  bench.tick(140);
  EXPECT_EQ(bench.rlc().pending_bytes(bench.slot), 3U + 3 + 64 * 7);
  bench.receive(amd(18, {.sn = 0, .so = 9340, .last = false}, sdu(5)));
  EXPECT_EQ(bench.rlc().pending_bytes(bench.slot), 3U + 3 + 63 * 7 + 3);
  EXPECT_EQ(bench.pull().size(), 3U + 3 + 63 * 7 + 3);
}

TEST(AmRx, SeventeenRangesOfOneSdu) {
  AmBench bench(srb_config());
  for (uint32_t i = 1; i <= 17; ++i) {  // the last one finds no room
    bench.receive(amd(12, {.sn = 0, .so = 10 * i, .last = false}, sdu(5)));
  }
  bench.tick(70);
  EXPECT_EQ(bench.pull().size(), 3U + 17 * 6) << "16 gaps and the end";
  bench.receive(amd(12, {.sn = 0, .so = 5, .last = false}, sdu(5)));
  bench.receive(amd(12, {.sn = 0, .so = 170, .last = false}, sdu(5)));
  bench.tick(70);
  EXPECT_EQ(bench.pull().size(), 3U + 17 * 6);
}

TEST(AmRx, Reestablishment) {
  AmBench bench(drb_config());
  bench.receive(amd(18, {.sn = 0}, sdu(5)));
  bench.receive(amd(18, {.sn = 2, .poll = true}, sdu(5)));
  bench.receive(amd(18, {.sn = 3, .last = false}, sdu(5)));
  {
    const rt::RtScope scope;
    bench.rlc().reestablish(2);
  }
  bench.bearer.epoch = 2;
  EXPECT_EQ(bench.small.free_blocks(), 128U);
  bench.tick(100);
  EXPECT_EQ(bench.pull(), Bytes{});
  bench.sink.sdus.clear();
  // Nothing is left of the old window.
  bench.receive(amd(18, {.sn = 2}, sdu(5)));
  bench.receive(amd(18, {.sn = 3, .so = 5}, sdu(5)));
  bench.receive(amd(18, {.sn = 0, .poll = true}, sdu(5)));
  EXPECT_EQ(delivered(bench).size(), 2U);
  EXPECT_EQ(bench.pull(), status(18, 1));
}

}  // namespace
}  // namespace gstack::ran
