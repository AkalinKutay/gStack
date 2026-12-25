#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "tests/common/rt_guard/require.h"
#include "tests/ran/rlc/am_test_bench.h"

GSTACK_REQUIRE_RT_GUARD();

// Transmitting side. The auditor checks every step as well; the expected octets and values here are
// worked out by hand from TS 38.322 V17.4.0.
namespace gstack::ran {
namespace {

using Type = RlcStatus::Type;
using Values = std::vector<uint32_t>;

TEST(AmTx, WholeSduAndSegments) {
  AmBench bench(drb_config());
  const Bytes a = bench.push(10);
  const Bytes b = bench.push(100);
  EXPECT_EQ(bench.rlc().pending_bytes(bench.slot), 10U + 100 + 2 * 3);
  EXPECT_EQ(bench.pull(200), amd(18, {.sn = 0}, a));
  EXPECT_EQ(bench.pull(43), amd(18, {.sn = 1, .last = false}, part(b, 0, 40)));
  EXPECT_EQ(bench.rlc().pending_bytes(bench.slot), 60U + 5);
  EXPECT_EQ(bench.pull(5), Bytes{}) << "no room for one byte behind the header with SO";
  EXPECT_EQ(bench.pull(6), amd(18, {.sn = 1, .so = 40, .last = false}, part(b, 40, 41)));
  // The buffers are empty behind it: poll (5.3.3.2).
  EXPECT_EQ(bench.pull(64), amd(18, {.sn = 1, .poll = true, .so = 41}, part(b, 41, 100)));
  EXPECT_EQ(bench.pull(), Bytes{});
  EXPECT_EQ(bench.rlc().pending_bytes(bench.slot), 0U);
}

TEST(AmTx, TwelveBitSn) {
  AmBench bench(srb_config());
  const Bytes a = bench.push(10);
  EXPECT_EQ(bench.pull(2), Bytes{});
  EXPECT_EQ(bench.pull(3), amd(12, {.sn = 0, .last = false}, part(a, 0, 1)));
  EXPECT_EQ(bench.pull(13), amd(12, {.sn = 0, .poll = true, .so = 1}, part(a, 1, 10)));
}

TEST(AmTx, HeadArrivalIsThatOfTheFirstSduNotSentCompletely) {
  AmBench bench(drb_config());
  EXPECT_EQ(bench.rlc().head_arrival_us(), std::nullopt);
  const uint32_t first = bench.now_us();
  bench.push(50);
  bench.tick(3);
  const uint32_t second = bench.now_us();
  bench.push(50);
  EXPECT_EQ(bench.rlc().head_arrival_us(), first);
  bench.pull(23);
  EXPECT_EQ(bench.rlc().head_arrival_us(), first);
  bench.pull();
  EXPECT_EQ(bench.rlc().head_arrival_us(), second);
  bench.pull();
  EXPECT_EQ(bench.rlc().head_arrival_us(), std::nullopt);
}

TEST(AmTx, PollsEveryPollPduAndPollByte) {
  RlcConfig config = drb_config();
  config.poll_pdu = 4;
  config.poll_byte = 1000;
  AmBench bench(config);
  std::vector<Bytes> sdus;
  for (const int size : {10, 10, 10, 10, 10, 990, 10, 1000, 10}) {
    sdus.push_back(bench.push(static_cast<size_t>(size)));
  }
  // After 4 PDUs, after 10 + 990 bytes, after 10 + 1000 bytes, and at the end
  const bool polls[] = {false, false, false, true, false, true, false, true, true};
  for (uint32_t sn = 0; sn < 9; ++sn) {
    EXPECT_EQ(bench.pull(), amd(18, {.sn = sn, .poll = polls[sn]}, sdus[sn])) << sn;
  }
}

TEST(AmTx, AcknowledgementsAreReportedOncePerRun) {
  AmBench bench(drb_config());
  for (int i = 0; i < 6; ++i) {
    bench.push(20);
  }
  bench.pull_all();
  bench.receive(status(18, 2));
  EXPECT_EQ(bench.reports(Type::Delivered), (Values{101}));
  bench.receive(status(18, 2));
  // 3 to 5 have arrived, 2 has not: the run does not get longer.
  bench.receive(status(18, 6, {{.sn = 2}}));
  EXPECT_EQ(bench.reports(Type::Delivered), (Values{101}));
  EXPECT_EQ(bench.pull_all().size(), 1U);
  bench.receive(status(18, 6));
  EXPECT_EQ(bench.reports(Type::Delivered), (Values{101, 105}));
  EXPECT_TRUE(bench.auditor->all_delivered());
}

TEST(AmTx, FullStatusRingDelaysTheReport) {
  AmBench bench(drb_config());
  bench.push(20);
  bench.push(20);
  bench.pull_all();
  bench.tick();
  bench.sink.statuses.clear();
  bench.sink.status_faults.fail(3);
  bench.receive(status(18, 1));
  bench.receive(status(18, 2));
  bench.tick();
  EXPECT_TRUE(bench.sink.statuses.empty());
  bench.tick();
  EXPECT_EQ(bench.reports(Type::Delivered), (Values{101}));
}

TEST(AmTx, FillIsReportedWhenItHasChanged) {
  AmBench bench(drb_config());
  bench.tick();
  EXPECT_EQ(bench.reports(Type::TxFill), Values{});
  bench.push(100);
  bench.push(50);
  bench.tick(2);
  EXPECT_EQ(bench.reports(Type::TxFill), (Values{150}));
  bench.pull(33);  // 30 bytes of data
  bench.sink.status_faults.fail(1);
  bench.tick(2);
  EXPECT_EQ(bench.reports(Type::TxFill), (Values{150, 120}));
  bench.pull_all();
  bench.tick(2);
  EXPECT_EQ(bench.reports(Type::TxFill), (Values{150, 120, 0}));
  // PDCP has counted this one, so it must hear that it is gone.
  bench.push(10);
  bench.pull();
  bench.tick(2);
  EXPECT_EQ(bench.reports(Type::TxFill), (Values{150, 120, 0, 0}));
  // The report is all that is left to do.
  bench.push(10);
  bench.pull();
  bench.receive(status(18, 4));
  bench.sink.status_faults.fail(1);
  bench.tick();
  EXPECT_EQ(bench.reports(Type::TxFill), (Values{150, 120, 0, 0}));
  bench.tick();
  EXPECT_EQ(bench.reports(Type::TxFill), (Values{150, 120, 0, 0, 0}));
}

TEST(AmTx, RetransmitsWhatIsMissing) {
  AmBench bench(drb_config());
  const std::vector<Bytes> sdus = bench.push_many(9, 100);
  for (int i = 0; i < 8; ++i) {
    bench.pull();
  }
  // 1 as a whole, bytes 10-19 and from 90 on of 3, 5 and 6
  bench.receive(status(18, 8,
                       {{.sn = 1},
                        {.sn = 3, .so_start = 10, .so_end = 19},
                        {.sn = 3, .so_start = 90, .so_end = 0xFFFF},
                        {.sn = 5, .range = 2}}));
  EXPECT_EQ(bench.rlc().pending_bytes(bench.slot), 3 * 103U + 2 * 15 + 103);
  EXPECT_EQ(bench.pull(), amd(18, {.sn = 1}, sdus[1]));
  EXPECT_EQ(bench.pull(), amd(18, {.sn = 3, .so = 10, .last = false}, part(sdus[3], 10, 20)));
  EXPECT_EQ(bench.pull(), amd(18, {.sn = 3, .so = 90}, part(sdus[3], 90, 100)));
  // Segmented again on the way
  EXPECT_EQ(bench.pull(63), amd(18, {.sn = 5, .last = false}, part(sdus[5], 0, 60)));
  EXPECT_EQ(bench.pull(25), amd(18, {.sn = 5, .so = 60, .last = false}, part(sdus[5], 60, 80)));
  EXPECT_EQ(bench.pull(25), amd(18, {.sn = 5, .so = 80}, part(sdus[5], 80, 100)));
  EXPECT_EQ(bench.pull(), amd(18, {.sn = 6}, sdus[6]));
  EXPECT_EQ(bench.pull(), amd(18, {.sn = 8, .poll = true}, sdus[8]));
  bench.receive(status(18, 9));
  EXPECT_TRUE(bench.auditor->all_delivered());
}

TEST(AmTx, NackRangeWithOffsetsAtBothEnds) {  // 6.2.3.15, E3 = 1
  AmBench bench(srb_config());
  const std::vector<Bytes> sdus = bench.push_many(5, 50);
  bench.pull_all();
  bench.receive(status(12, 5, {{.sn = 1, .range = 3, .so_start = 40, .so_end = 9}}));
  EXPECT_EQ(bench.pull(), amd(12, {.sn = 1, .so = 40}, part(sdus[1], 40, 50)));
  EXPECT_EQ(bench.pull(), amd(12, {.sn = 2}, sdus[2]));
  EXPECT_EQ(bench.pull(), amd(12, {.sn = 3, .poll = true, .last = false}, part(sdus[3], 0, 10)));
  EXPECT_EQ(bench.pull(), Bytes{});
}

TEST(AmTx, NacksForTheSameSduAddUp) {
  AmBench bench(srb_config());
  const Bytes sdu = bench.push(100);
  bench.push(100);
  bench.pull_all();
  bench.receive(status(12, 1, {{.sn = 0, .so_start = 10, .so_end = 19}}));
  bench.receive(status(12, 1, {{.sn = 0, .so_start = 30, .so_end = 39}}));
  bench.receive(status(12, 1, {{.sn = 0, .so_start = 20, .so_end = 25}}));
  bench.receive(status(12, 1, {{.sn = 0, .so_start = 12, .so_end = 13}}));
  EXPECT_EQ(bench.pull(), amd(12, {.sn = 0, .so = 10, .last = false}, part(sdu, 10, 26)));
  bench.receive(status(12, 1, {{.sn = 0}}));
  EXPECT_EQ(bench.pull_all().size(), 1U) << "the whole SDU holds the other part";
}

TEST(AmTx, NackRangesOverManySdus) {
  AmBench bench(drb_config());
  const std::vector<Bytes> sdus = bench.push_many(300, 10);
  bench.pull_all();
  const Bytes many =
      status(18, 300, {{.sn = 60, .range = 140}, {.sn = 250, .so_start = 3, .so_end = 5}});
  for (int i = 0; i < 2; ++i) {  // the second one says nothing new
    bench.receive(many);
    EXPECT_EQ(bench.reports(Type::Delivered), (Values{159}));
    EXPECT_EQ(bench.rlc().pending_bytes(bench.slot), 140U * 13 + 3 + 5);
  }
  // Most of them have come after all.
  bench.receive(status(
      18, 300,
      {{.sn = 60, .so_start = 2, .so_end = 4}, {.sn = 64, .range = 2}, {.sn = 130, .range = 70}}));
  EXPECT_EQ(bench.rlc().pending_bytes(bench.slot), (1U + 2 + 70) * 13);
  const std::vector<Bytes> pdus = bench.pull_all();
  ASSERT_EQ(pdus.size(), 73U);
  EXPECT_EQ(pdus[0], amd(18, {.sn = 60}, sdus[60]));
  EXPECT_EQ(pdus[2], amd(18, {.sn = 65}, sdus[65]));
  EXPECT_EQ(pdus[3], amd(18, {.sn = 130}, sdus[130]));
  EXPECT_EQ(pdus[72], amd(18, {.sn = 199, .poll = true}, sdus[199]));
  bench.receive(status(18, 300, {{.sn = 191, .range = 2}}));
  EXPECT_EQ(bench.reports(Type::Delivered), (Values{159, 290}));
  EXPECT_EQ(bench.pull_all().size(), 2U);
  bench.receive(status(18, 300));
  EXPECT_TRUE(bench.auditor->all_delivered());
}

// Two parts that together are the whole SDU, and then a NACK for all of it
TEST(AmTx, NackForAnSduThatIsPendingInParts) {
  AmBench bench(drb_config());
  const std::vector<Bytes> sdus = bench.push_many(3, 20);
  bench.pull_all();
  bench.receive(status(
      18, 2, {{.sn = 1, .so_start = 0, .so_end = 9}, {.sn = 1, .so_start = 10, .so_end = 0xFFFF}}));
  EXPECT_EQ(bench.rlc().pending_bytes(bench.slot), 23U);
  bench.receive(status(18, 2, {{.sn = 1}}));
  EXPECT_EQ(bench.rlc().pending_bytes(bench.slot), 23U);
  bench.receive(status(18, 3, {{.sn = 1, .range = 2}}));
  EXPECT_EQ(bench.rlc().pending_bytes(bench.slot), 46U);
  EXPECT_EQ(bench.pull(), amd(18, {.sn = 1}, sdus[1]));
  EXPECT_EQ(bench.pull(), amd(18, {.sn = 2, .poll = true}, sdus[2]));
  EXPECT_EQ(bench.pull(), Bytes{});
  bench.receive(status(18, 3));
  EXPECT_TRUE(bench.auditor->all_delivered());
}

// Only what is below ACK_SN has arrived, also if the PDU names an SDU behind it.
TEST(AmTx, NackBehindAckSn) {
  AmBench bench(drb_config());
  const std::vector<Bytes> sdus = bench.push_many(8, 20);
  bench.pull_all();
  bench.receive(status(18, 2, {{.sn = 5}, {.sn = 6, .range = 2}}));
  EXPECT_EQ(bench.reports(Type::Delivered), (Values{101}));
  EXPECT_EQ(bench.rlc().pending_bytes(bench.slot), 3U * 23);
  EXPECT_EQ(bench.pull(), amd(18, {.sn = 5}, sdus[5]));
  bench.pull_all();
  bench.receive(status(18, 8, {{.sn = 3}}));
  EXPECT_EQ(bench.reports(Type::Delivered), (Values{101, 102})) << "2 arrives only now";
  EXPECT_EQ(bench.pull(), amd(18, {.sn = 3, .poll = true}, sdus[3]));
  bench.receive(status(18, 8));
  EXPECT_TRUE(bench.auditor->all_delivered());
}

TEST(AmTx, WindowGoesAround) {
  AmBench bench(drb_config(), {.window = 64});
  for (uint32_t base = 0; base < 5 * 48; base += 48) {
    bench.tick();
    const std::vector<Bytes> sdus = bench.push_many(48, 10);
    EXPECT_EQ(bench.pull_all().size(), 48U);
    bench.receive(status(18, base + 48, {{.sn = base + 5}, {.sn = base + 7, .range = 30}}));
    EXPECT_EQ(bench.reports(Type::Delivered).back(), 100 + base + 4);
    const std::vector<Bytes> pdus = bench.pull_all();
    ASSERT_EQ(pdus.size(), 31U);
    EXPECT_EQ(pdus[0], amd(18, {.sn = base + 5}, sdus[5]));
    EXPECT_EQ(pdus[30], amd(18, {.sn = base + 36, .poll = true}, sdus[36]));
    bench.receive(status(18, base + 48));
    EXPECT_EQ(bench.reports(Type::Delivered).back(), 100 + base + 47);
  }
  EXPECT_TRUE(bench.auditor->all_delivered());
}

TEST(AmTx, PeerMissesWhatWasNotSentYet) {
  AmBench bench(srb_config());
  const Bytes sdu = bench.push(100);
  bench.pull(42);
  bench.pull(44);
  // The peer has bytes 40-79 and cannot know that the rest is still to come.
  bench.receive(status(
      12, 1,
      {{.sn = 0, .so_start = 0, .so_end = 39}, {.sn = 0, .so_start = 80, .so_end = 0xFFFF}}));
  EXPECT_EQ(bench.pull(), amd(12, {.sn = 0, .last = false}, part(sdu, 0, 40)));
  EXPECT_EQ(bench.pull(), amd(12, {.sn = 0, .poll = true, .so = 80}, part(sdu, 80, 100)));
  bench.receive(status(12, 1));
  EXPECT_TRUE(bench.auditor->all_delivered());
}

TEST(AmTx, StatusPdusThatChangeNothing) {
  AmBench bench(srb_config());
  for (int i = 0; i < 4; ++i) {
    bench.push(30);
  }
  for (int i = 0; i < 3; ++i) {
    bench.pull();
  }
  bench.pull(12);  // 10 bytes of the last one
  bench.receive(status(12, 1));
  const auto nothing = [&](const Bytes& pdu, const char* why) {
    bench.tick();  // the entity reads a few STATUS PDUs in a slot only
    bench.receive(pdu);
    EXPECT_EQ(bench.reports(Type::Delivered), (Values{100})) << why;
    EXPECT_EQ(bench.rlc().pending_bytes(bench.slot), 20U + 4) << why;
  };
  nothing(status(12, 0), "older than TX_Next_Ack");
  nothing(status(12, 5), "beyond what was sent");
  nothing(status(12, 0xFFF, {{.sn = 1}}), "beyond what was sent");
  nothing(status(12, 3, {{.sn = 2}, {.sn = 1}}), "not in ascending order");
  nothing(status(12, 3, {{.sn = 1, .range = 2}, {.sn = 2}}), "one SDU twice");
  nothing(status(12, 3, {{.sn = 1, .so_start = 30, .so_end = 0xFFFF}}), "SOstart behind the SDU");
  nothing(status(12, 3, {{.sn = 1, .so_start = 3, .so_end = 30}}), "SOend behind the SDU");
  nothing(status(12, 3, {{.sn = 1, .so_start = 3, .so_end = 2}}), "SOend before SOstart");
  nothing(status(12, 3,
                 {{.sn = 1, .so_start = 3, .so_end = 9}, {.sn = 1, .so_start = 9, .so_end = 12}}),
          "bytes twice");
  nothing(status(12, 3, {{.sn = 1, .range = 0xFF}, {.sn = 2}}), "a range that swallows the next");
  Bytes cut = status(12, 3, {{.sn = 1}, {.sn = 2}});
  cut.pop_back();
  nothing(cut, "too short");
  Bytes reserved = status(12, 3);
  reserved[0] |= 0x10;
  nothing(reserved, "a reserved CPT");
  nothing({}, "empty");
  nothing({0x00}, "one octet");
  // This one acknowledges the last SDU, too, although not all of it was sent.
  bench.tick();
  bench.receive(status(12, 4));
  EXPECT_EQ(bench.reports(Type::Delivered), (Values{100, 102}));
  EXPECT_EQ(bench.rlc().pending_bytes(bench.slot), 20U + 4);
  EXPECT_EQ(bench.pull_all().size(), 1U);
  bench.receive(status(12, 4, {{.sn = 3}}));
  EXPECT_EQ(bench.rlc().pending_bytes(bench.slot), 30U + 2) << "it is lost all the same";
}

TEST(AmTx, StatusPdusBeyondTheEighthOfASlotAreIgnored) {
  AmBench bench(srb_config());
  for (int i = 0; i < 9; ++i) {
    bench.push(30);
  }
  bench.pull_all();
  for (uint32_t ack = 1; ack <= 9; ++ack) {
    bench.receive(status(12, ack));
  }
  EXPECT_EQ(bench.reports(Type::Delivered).back(), 107U);
  bench.tick();
  bench.receive(status(12, 9));
  EXPECT_EQ(bench.reports(Type::Delivered).back(), 108U);
}

TEST(AmTx, PollRetransmitWithEmptyBuffers) {  // 5.3.3.4
  AmBench bench(srb_config());
  bench.push(30);
  const Bytes last = bench.push(30);
  bench.pull_all();
  bench.tick(89);
  EXPECT_EQ(bench.pull(), Bytes{});
  bench.tick();  // 45 ms
  EXPECT_EQ(bench.pull(), amd(12, {.sn = 1, .poll = true}, last));
  EXPECT_EQ(bench.pull(), Bytes{});
  // A STATUS PDU about POLL_SN stops the timer, whatever it says.
  bench.tick(50);
  bench.receive(status(12, 2, {{.sn = 1}}));
  EXPECT_EQ(bench.pull(), amd(12, {.sn = 1, .poll = true}, last));
  // Also a negative one that is not below ACK_SN
  bench.tick(50);
  bench.receive(status(12, 1, {{.sn = 1}}));
  EXPECT_EQ(bench.pull(), amd(12, {.sn = 1, .poll = true}, last));
  bench.tick(50);
  bench.receive(status(12, 2));
  bench.tick(200);
  EXPECT_EQ(bench.pull(), Bytes{});
}

TEST(AmTx, PollRetransmitWithDataWaiting) {
  RlcConfig config = srb_config();
  config.poll_pdu = 1;
  AmBench bench(config);
  bench.push(30);
  bench.pull(20);
  bench.tick(90);
  // The rest of the SDU goes with the poll; nothing is sent twice.
  const std::vector<Bytes> pdus = bench.pull_all();
  ASSERT_EQ(pdus.size(), 1U);
  EXPECT_EQ(pdus[0].size(), 12U + 4);
}

TEST(AmTx, PollRetransmitTakesTheLastSduThatIsNotAcknowledged) {
  AmBench bench(srb_config());
  const std::vector<Bytes> sdus = bench.push_many(4, 30);
  bench.pull_all();
  bench.receive(status(12, 4, {{.sn = 1}}));
  EXPECT_EQ(bench.pull(), amd(12, {.sn = 1, .poll = true}, sdus[1]));  // POLL_SN = 3
  bench.tick(90);
  EXPECT_EQ(bench.pull(), amd(12, {.sn = 1, .poll = true}, sdus[1]));
}

// t-PollRetransmit runs out while a retransmission waits for its transport block. The peer then
// acknowledges just that SDU, and no PDU is left that could carry the poll for the last one.
TEST(AmTx, PollThatLosesItsPduTakesAnotherOne) {  // 5.3.3.4
  AmBench bench(srb_config());
  const std::vector<Bytes> sdus = bench.push_many(3, 30);
  bench.pull_all();  // 2 has the poll and gets lost
  bench.tick(20);
  bench.receive(status(12, 2, {{.sn = 0}}));
  bench.tick(75);  // no resources meanwhile; 45 ms are over
  bench.receive(status(12, 2));
  EXPECT_EQ(bench.rlc().pending_bytes(bench.slot), 0U);
  bench.tick();
  EXPECT_EQ(bench.pull(), amd(12, {.sn = 2, .poll = true}, sdus[2]));
  bench.receive(status(12, 3));
  EXPECT_TRUE(bench.auditor->all_delivered());
}

TEST(AmTx, PollThatLosesItsPduGoesWithNewData) {
  AmBench bench(srb_config());
  bench.push_many(3, 30);
  bench.pull_all();
  bench.tick(20);
  bench.receive(status(12, 2, {{.sn = 0}}));
  bench.tick(75);
  bench.receive(status(12, 2));
  const Bytes a = bench.push(30);
  const Bytes b = bench.push(30);
  bench.tick();
  EXPECT_EQ(bench.pull(), amd(12, {.sn = 3, .poll = true}, a));
  EXPECT_EQ(bench.pull(), amd(12, {.sn = 4, .poll = true}, b));
  bench.receive(status(12, 5));
  EXPECT_TRUE(bench.auditor->all_delivered());
}

TEST(AmTx, MaxRetxThreshold) {
  RlcConfig config = srb_config();
  config.max_retx_threshold = 3;
  AmBench bench(config);
  bench.push(30);
  bench.pull_all();
  // RETX_COUNT 0, 1, 2
  for (int i = 0; i < 3; ++i) {
    bench.tick(90);
    EXPECT_EQ(bench.pull_all().size(), 1U);
    EXPECT_TRUE(bench.sink.max_retx.empty());
  }
  bench.tick(90);
  ASSERT_EQ(bench.sink.max_retx.size(), 1U);
  EXPECT_EQ(bench.sink.max_retx[0].lcid, kBearer.lcid);
  EXPECT_EQ(bench.sink.max_retx[0].ue, kBearer.ue);
  // Nobody pulls any more: the SDU stays pending and is not counted again.
  bench.tick(500);
  EXPECT_EQ(bench.sink.max_retx.size(), 1U);
}

TEST(AmTx, RetxCountGoesUpOncePerStatusPdu) {
  RlcConfig config = srb_config();
  config.max_retx_threshold = 2;
  AmBench bench(config);
  bench.push(100);
  bench.push(10);
  bench.pull_all();
  const Bytes two_parts = status(
      12, 2, {{.sn = 0, .so_start = 10, .so_end = 19}, {.sn = 0, .so_start = 30, .so_end = 39}});
  bench.receive(two_parts);  // 0
  bench.pull_all();
  bench.receive(two_parts);  // 1
  bench.receive(two_parts);  // pending already
  bench.pull(14);            // the first part
  EXPECT_TRUE(bench.sink.max_retx.empty());
  bench.receive(two_parts);  // the first part is not pending any more: 2
  EXPECT_EQ(bench.sink.max_retx.size(), 1U);
}

TEST(AmTx, WindowStalls) {
  AmBench bench(srb_config(), {.window = 16});
  const std::vector<Bytes> sdus = bench.push_many(20, 30);
  const std::vector<Bytes> pdus = bench.pull_all();
  ASSERT_EQ(pdus.size(), 16U);
  EXPECT_EQ(pdus[14], amd(12, {.sn = 14}, sdus[14]));
  EXPECT_EQ(pdus[15], amd(12, {.sn = 15, .poll = true}, sdus[15])) << "no new SDU can follow";
  EXPECT_EQ(bench.rlc().pending_bytes(bench.slot), 0U);
  bench.tick(90);
  EXPECT_EQ(bench.pull(), amd(12, {.sn = 15, .poll = true}, sdus[15]));
  bench.receive(status(12, 16, {{.sn = 1}}));
  EXPECT_EQ(bench.pull(), amd(12, {.sn = 1}, sdus[1])) << "SN 16 fits into the window now";
  EXPECT_EQ(bench.pull(), amd(12, {.sn = 16, .poll = true}, sdus[16]));
  EXPECT_EQ(bench.pull(), Bytes{});
  bench.receive(status(12, 17));
  EXPECT_EQ(bench.pull_all().size(), 3U);
  bench.receive(status(12, 20));
  EXPECT_TRUE(bench.auditor->all_delivered());
}

TEST(AmTx, AmWindowSizeIsTheLimitWithTwelveBits) {
  AmBench bench(srb_config(), {.window = 8192, .blocks = 2100});
  for (int i = 0; i < 2060; ++i) {
    bench.push(5);
  }
  EXPECT_EQ(bench.pull_all().size(), 2048U);
  bench.receive(status(12, 2048));
  EXPECT_EQ(bench.pull_all().size(), 12U);
}

// The list of parts holds 128. The auditor does not know that limit, so it is not here.
TEST(AmTx, TooManyPartsBecomeWholeSdus) {
  AmBench bench(drb_config(), {.audited = false});
  std::vector<Bytes> sdus;
  std::vector<NackFields> nacks;
  for (uint32_t sn = 0; sn < 90; ++sn) {
    sdus.push_back(bench.push(100));
    nacks.push_back({.sn = sn, .so_start = 10, .so_end = 19});
    nacks.push_back({.sn = sn, .so_start = 50, .so_end = 0xFFFF});
  }
  bench.pull_all();
  bench.receive(status(18, 90, nacks));
  // A part of an SDU that is cut again needs an entry as well.
  std::vector<std::vector<bool>> sent(90, std::vector<bool>(100, false));
  uint32_t bytes = 0;
  const uint32_t pending = bench.rlc().pending_bytes(bench.slot);
  for (const size_t room : {7U, 40U, 1000U}) {
    for (int i = 0; i < 30; ++i) {
      const Bytes pdu = bench.pull(room);
      ASSERT_FALSE(pdu.empty());
      bytes += static_cast<uint32_t>(pdu.size());
      const uint32_t sn = pdu[2];
      const bool has_so = (pdu[0] & 0x20) != 0;
      const size_t so = has_so ? static_cast<size_t>(pdu[3] << 8 | pdu[4]) : 0;
      const Bytes data(pdu.begin() + (has_so ? 5 : 3), pdu.end());
      ASSERT_EQ(data, part(sdus[sn], so, so + data.size()));
      std::fill_n(sent[sn].begin() + static_cast<std::ptrdiff_t>(so), data.size(), true);
    }
  }
  for (const Bytes& pdu : bench.pull_all()) {
    bytes += static_cast<uint32_t>(pdu.size());
    const bool has_so = (pdu[0] & 0x20) != 0;
    const size_t so = has_so ? static_cast<size_t>(pdu[3] << 8 | pdu[4]) : 0;
    std::fill_n(sent[pdu[2]].begin() + static_cast<std::ptrdiff_t>(so),
                pdu.size() - (has_so ? 5 : 3), true);
  }
  EXPECT_EQ(bench.rlc().pending_bytes(bench.slot), 0U);
  EXPECT_GE(bytes, pending);
  for (const std::vector<bool>& sdu : sent) {
    for (size_t i = 0; i < 100; ++i) {
      ASSERT_TRUE(sdu[i] || i < 10 || (i >= 20 && i < 50)) << i;
    }
  }
  bench.receive(status(18, 90));
  EXPECT_EQ(bench.reports(Type::Delivered).back(), 189U);
}

TEST(AmTx, Reestablishment) {
  AmBench bench(drb_config());
  for (int i = 0; i < 5; ++i) {
    bench.push(30);
  }
  bench.pull(33);
  bench.pull(33);
  bench.pull(10);
  bench.sink.status_faults.fail(1);
  bench.receive(status(18, 1));
  {
    const rt::RtScope scope;
    bench.rlc().reestablish(9);
  }
  bench.bearer.epoch = 9;
  ASSERT_EQ(bench.reports(Type::Delivered), (Values{100}));
  EXPECT_EQ(bench.sink.statuses.back().bearer.epoch, kBearer.epoch) << "still of the old epoch";
  EXPECT_EQ(bench.pull(), Bytes{});
  bench.next_pdcp_sn = 0;
  const Bytes sdu = bench.push(30);
  EXPECT_EQ(bench.pull(), amd(18, {.sn = 0, .poll = true}, sdu));
  bench.receive(status(18, 1));
  EXPECT_EQ(bench.sink.statuses.back().value, 0U);
  EXPECT_EQ(bench.sink.statuses.back().bearer.epoch, 9);
}

// A part of the first SDU was pending for retransmission. Its place in the window belongs to
// another SDU now, of which nothing is pending; that of the SDU behind it goes out.
TEST(AmTx, ReestablishmentForgetsThePartsThatArePending) {
  AmBench bench(drb_config());
  bench.push(30);
  bench.pull_all();
  bench.receive(status(18, 1, {{.sn = 0, .so_start = 10, .so_end = 19}}));
  EXPECT_EQ(bench.rlc().pending_bytes(bench.slot), 10U + 5);
  {
    const rt::RtScope scope;
    bench.rlc().reestablish(9);
  }
  bench.bearer.epoch = 9;
  const std::vector<Bytes> sdus = bench.push_many(2, 30);
  EXPECT_EQ(bench.pull_all().size(), 2U);
  bench.receive(status(18, 0, {{.sn = 1}}));
  EXPECT_EQ(bench.pull(), amd(18, {.sn = 1, .poll = true}, sdus[1]));
  EXPECT_EQ(bench.pull(), Bytes{});
}

TEST(AmTx, ReconfigurationKeepsTheData) {
  AmBench bench(drb_config());
  bench.push(30);
  bench.push(30);
  bench.pull();
  RlcConfig config = drb_config();
  config.t_poll_retransmit_ms = 20;
  config.poll_pdu = 1;
  {
    const rt::RtScope scope;
    bench.rlc().reconfigure(config);
  }
  bench.pull();
  bench.tick(40);
  EXPECT_EQ(bench.pull_all().size(), 1U);
  EXPECT_EQ(bench.rlc().discard_expired(0xFFFFFFFF), 0U);
}

}  // namespace
}  // namespace gstack::ran
