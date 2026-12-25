#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <numeric>
#include <utility>
#include <vector>

#include "tests/common/rt_guard/require.h"
#include "tests/ran/pdcp/support.h"

GSTACK_REQUIRE_RT_GUARD();

namespace gstack::ran::test {
namespace {

using pdcp::kRlcFillTarget;

SecurityConfig plain() { return SecurityConfig{}; }

End::Setup setup(const PdcpConfig& config, const SecurityConfig& security = plain()) {
  End::Setup setup;
  setup.config = config;
  setup.security = security;
  return setup;
}

// The number in the SDU of a PDU without security.
uint32_t number_in(const Pdu& pdu, size_t header) {
  return uint32_t{pdu.bytes[header]} << 24 | uint32_t{pdu.bytes[header + 1]} << 16 |
         uint32_t{pdu.bytes[header + 2]} << 8 | pdu.bytes[header + 3];
}
std::vector<uint32_t> numbers_in(const std::vector<Pdu>& pdus, size_t header) {
  std::vector<uint32_t> numbers;
  numbers.reserve(pdus.size());
  for (const Pdu& pdu : pdus) {
    numbers.push_back(number_in(pdu, header));
  }
  return numbers;
}
std::vector<uint32_t> sns(const std::vector<Pdu>& pdus) {
  std::vector<uint32_t> numbers;
  numbers.reserve(pdus.size());
  for (const Pdu& pdu : pdus) {
    numbers.push_back(pdu.sn);
  }
  return numbers;
}
std::vector<uint32_t> range(uint32_t first, uint32_t end) {
  std::vector<uint32_t> numbers(end - first);
  std::iota(numbers.begin(), numbers.end(), first);
  return numbers;
}

TEST(PdcpDrbTx, PdusLeaveInTheOrderOfArrival) {
  End end(setup(am_config()));
  end.send(Bytes{0x11, 0x22}, 500);
  end.send(Bytes{0x33}, 600);
  EXPECT_EQ(end.pump(), 9U);
  const std::vector<Pdu> pdus = end.take();
  ASSERT_EQ(pdus.size(), 2U);
  EXPECT_EQ(pdus[0].bytes, (Bytes{0x80, 0x00, 0x00, 0x11, 0x22}));
  EXPECT_EQ(pdus[1].bytes, (Bytes{0x80, 0x00, 0x01, 0x33}));
  EXPECT_EQ(sns(pdus), (std::vector<uint32_t>{0, 1}));
  EXPECT_EQ(pdus[0].arrival_us, 500U);
  EXPECT_EQ(pdus[1].arrival_us, 600U);
  EXPECT_EQ(pdus[0].epoch, kEpoch);
  EXPECT_EQ(end.pump(), 0U);
}

TEST(PdcpDrbTx, AnSduBeyondTheBudgetWaits) {
  End end(setup(am_config()));
  end.send(bytes_of(0, 100));
  end.send(bytes_of(1, 200));
  EXPECT_EQ(end.pump(102), 0U);
  EXPECT_EQ(end.pump(103), 103U);
  EXPECT_EQ(end.pump(202), 0U);
  EXPECT_EQ(end.pump(1000), 203U);
  EXPECT_EQ(sns(end.take()), range(0, 2));
}

// The target of ran-protocols.md 4.2: what RLC reported plus what it has not taken yet.
TEST(PdcpDrbTx, RlcGetsNoMoreThanTheTarget) {
  End end(setup(am_config()));
  for (uint32_t i = 0; i < 400; ++i) {
    end.send(bytes_of(i, 997));  // PDUs of 1000 bytes
  }
  EXPECT_EQ(end.pump_all(), 77'000U);
  EXPECT_EQ(end.take().size(), 77U);
  // RLC has them and says so at the start of the next tick.
  end.fill(77'000);
  EXPECT_EQ(end.pump(), 0U);
  end.fill(70'500);
  EXPECT_EQ(end.pump(), 6'000U);
  EXPECT_EQ(end.pump(), 0U);
  end.fill(60'000);  // reported before RLC took the last ones
  EXPECT_EQ(end.pump(), 11'000U);
  EXPECT_EQ(end.take().size(), 17U);
  end.fill(90'000);
  EXPECT_EQ(end.pump(), 0U);
}

// RLC reports its fill when it changes. One that sends everything in the slot in which it came
// reports nothing, and the sender must not wait for it.
TEST(PdcpDrbTx, AnRlcThatIsAlwaysEmptyNeedsNoReports) {
  End end(setup(am_config()));
  uint32_t next = 0;
  for (int slot = 0; slot < 200; ++slot) {
    for (int i = 0; i < 10; ++i) {
      end.send(bytes_of(next++, 1000));
    }
    EXPECT_EQ(end.pump(), 10'030U) << slot;
    const std::vector<Pdu> pdus = end.take();
    ASSERT_EQ(pdus.size(), 10U);
    end.delivered(pdus.back().sn);
  }
}

TEST(PdcpDrbTx, AFullRingKeepsTheRestInTheQueue) {
  End::Setup config = setup(am_config());
  config.small_blocks = 9000;
  End end(config);
  for (uint32_t i = 0; i < 9000; ++i) {
    end.send(bytes_of(i, 4));
  }
  EXPECT_EQ(end.pump_all(), 8192U * 7);
  std::vector<uint32_t> numbers = numbers_in(end.take(), 3);
  EXPECT_EQ(end.pump_all(), 808U * 7);
  const std::vector<uint32_t> rest = numbers_in(end.take(), 3);
  numbers.insert(numbers.end(), rest.begin(), rest.end());
  EXPECT_EQ(numbers, range(0, 9000));
}

// TS 38.323 V17.5.0 5.2.1, note 1: less than half of the SNs on the way.
TEST(PdcpDrbTx, TheWindowLimitsWhatIsOnTheWay) {
  for (const bool am : {true, false}) {
    End::Setup start = setup(um_config());
    start.config.rlc_am = am;
    start.small_blocks = 2100;
    End end(start);
    for (uint32_t i = 0; i < 2050; ++i) {
      end.send(bytes_of(i, 4));
    }
    EXPECT_EQ(sns(end.take_all()), range(0, 2047));
    end.delivered(1);
    EXPECT_EQ(sns(end.take_all()), range(2047, 2049));
    end.delivered(2048);
    EXPECT_EQ(sns(end.take_all()), range(2049, 2050));
  }
}

// The SN wraps, COUNT goes on: checked with the receiver of the UE, which has to find the same
// COUNT.
TEST(PdcpDrbTx, CountGoesOnWhereTheSnWraps) {
  for (const uint8_t bits : {uint8_t{12}, uint8_t{18}}) {
    PdcpConfig config = um_config();
    config.sn_bits = bits;
    End::Setup tx = setup(config, security(NeaId::Nea2, NiaId::Nia2, true, 1));
    End::Setup rx = tx;
    rx.side = PdcpSide::Ue;
    End gnb(tx), ue(rx);
    const uint32_t total = (3U << bits) + 5;
    uint32_t next = 0;
    while (next < total) {
      for (int i = 0; i < 1000 && next < total; ++i) {
        gnb.send(bytes_of(next++, 5));
      }
      for (const Pdu& pdu : gnb.take_all()) {
        ue.receive(pdu.bytes);
        gnb.delivered(pdu.sn);
      }
    }
    ASSERT_EQ(ue.sink.sdus.size(), total);
    EXPECT_TRUE(ue.sink.failures.empty());
    EXPECT_EQ(ue.sink.sdus.back().count, total - 1);
    EXPECT_EQ(ue.sink.sdus.back().sdu, bytes_of(total - 1, 5));
  }
}

// TS 38.323 6.3.5: COUNT does not wrap. 4.5: ran-cp hears of it 2^20 before.
TEST(PdcpDrbTx, CountEndsBeforeItWraps) {
  End::Setup start = setup(am_config());
  start.first_count = 0xFFF00000U - 2;
  End end(start);
  end.send(bytes_of(0, 4));
  end.pump();
  EXPECT_TRUE(end.sink.thresholds.empty());
  end.send(bytes_of(1, 4));
  end.send(bytes_of(2, 4));
  end.pump();
  end.send(bytes_of(3, 4));
  end.pump();
  EXPECT_EQ(end.sink.thresholds, (std::vector<uint32_t>{0xFFF00001U}));

  start.first_count = UINT32_MAX - 2;
  End last(start);
  for (uint32_t i = 0; i < 5; ++i) {
    last.send(bytes_of(i, 4));
  }
  const std::vector<Pdu> pdus = last.take_all();
  EXPECT_EQ(sns(pdus), (std::vector<uint32_t>{0x3FFFD, 0x3FFFE}));
  EXPECT_EQ(last.sink.thresholds.size(), 1U);
}

TEST(PdcpDrbTx, TheSdapHeaderStaysReadable) {
  for (const PdcpSide side : {PdcpSide::Gnb, PdcpSide::Ue}) {
    PdcpConfig config = am_config();
    (side == PdcpSide::Gnb ? config.sdap_dl_header : config.sdap_ul_header) = true;
    End::Setup start = setup(config, security(NeaId::Nea2, NiaId::Nia2, true, 1));
    start.side = side;
    End end(start);
    end.send(Bytes(40, 0x49));
    end.pump();
    const std::vector<Pdu> pdus = end.take();
    ASSERT_EQ(pdus.size(), 1U);
    ASSERT_EQ(pdus[0].bytes.size(), 47U);
    EXPECT_EQ(pdus[0].bytes[3], 0x49);
    EXPECT_NE(Bytes(pdus[0].bytes.begin() + 4, pdus[0].bytes.begin() + 20), Bytes(16, 0x49));
  }
}

// --- discardTimer -----------------------------------------------------------------------------

TEST(PdcpDrbTx, ExpiredSdusGoWithoutAnSn) {
  End end(setup(am_config()));  // 150 ms
  end.tick(1'000'000);
  end.send(bytes_of(0, 10), 1'000'000);
  end.pump();
  end.send(bytes_of(1, 10), 1'010'000);
  end.send(bytes_of(2, 10), 1'020'000);
  end.send(bytes_of(3, 10), 1'020'001);
  end.tick(1'159'999);
  end.tick(1'170'000);  // 1 and 2 are 150 ms old or older
  end.send(bytes_of(4, 10), 1'170'000);
  const std::vector<Pdu> pdus = end.take_all();
  EXPECT_EQ(numbers_in(pdus, 3), (std::vector<uint32_t>{0, 3, 4}));
  EXPECT_EQ(sns(pdus), range(0, 3));
}

TEST(PdcpDrbTx, TheDiscardTimerCrossesTheWrapOfTheClock) {
  End end(setup(am_config()));
  const uint64_t wrap = uint64_t{1} << 32;
  end.tick(wrap - 100'000);
  end.send(bytes_of(0, 10), static_cast<uint32_t>(wrap - 100'000));
  end.send(bytes_of(1, 10), 10);  // read from the clock after the tick
  end.tick(wrap - 90'000);
  end.tick(wrap + 49'999);
  EXPECT_EQ(end.pump(26), 26U);  // both are still there
  EXPECT_EQ(numbers_in(end.take(), 3), range(0, 2));
  end.send(bytes_of(2, 10), static_cast<uint32_t>(wrap - 100'000));
  end.send(bytes_of(3, 10), 10);
  end.tick(wrap + 50'000);
  EXPECT_EQ(numbers_in(end.take_all(), 3), range(3, 4));
}

// Without a tick() there is no time to compare with, least of all that of an earlier DRB.
TEST(PdcpDrbTx, NothingExpiresBeforeTheFirstTick) {
  End end(setup(am_config()));
  end.send(bytes_of(0, 10), 0x90000000);
  EXPECT_EQ(end.pump(), 13U);
}

TEST(PdcpDrbTx, AnInfiniteDiscardTimerNeverExpires) {
  PdcpConfig config = am_config();
  config.discard_ms = kInf16;
  End end(setup(config));
  end.send(bytes_of(0, 10), 0);
  end.tick(2'000'000'000);
  EXPECT_EQ(end.pump(), 13U);
  end.send(bytes_of(1, 10), 0);
  config.discard_ms = 10;
  {
    const rt::RtScope scope;
    end.drb().tx.reconfigure(config);
  }
  end.tick(2'000'000'001);
  EXPECT_EQ(end.pump(), 0U);
}

// --- What does not get in ---------------------------------------------------------------------

TEST(PdcpDrbTx, SdusWithoutDataOrWithTooMuchAreDropped) {
  PdcpConfig config = am_config();
  config.sdap_dl_header = true;
  End end(setup(config));
  end.send(Bytes{});
  end.send(Bytes{0x40});  // only the SDAP header
  end.send(Bytes(9001, 1));
  end.send(Bytes(9000, 2));
  EXPECT_EQ(end.pump(), 9003U);
  EXPECT_EQ(sns(end.take()), range(0, 1));
}

TEST(PdcpDrbTxDeathTest, AnSduNeedsRoomAroundIt) {
  End end(setup(am_config()));
  const auto send = [&](uint32_t offset, uint32_t size) {
    BufferPtr sdu = end.small.buffer(Bytes(size, 1), offset);
    end.drb().tx.on_sdu(std::move(sdu), 0);
  };
  EXPECT_DEATH(send(2, 10), "no room");
  EXPECT_DEATH(send(3, 2304 - 6), "no room");
  send(3, 2304 - 7);
  EXPECT_EQ(end.pump(), 2300U);
}

// --- Confirmation ------------------------------------------------------------------------------

TEST(PdcpDrbTx, AmKeepsAnSduUntilItWasDelivered) {
  End end(setup(am_config()));
  const size_t blocks = end.small.free_blocks();
  for (uint32_t i = 0; i < 10; ++i) {
    end.send(bytes_of(i, 10));
  }
  EXPECT_EQ(end.take_all().size(), 10U);
  EXPECT_EQ(end.small.free_blocks(), blocks - 10);
  end.delivered(0x3FFFF);  // of a Control PDU before the first Data PDU
  EXPECT_EQ(end.small.free_blocks(), blocks - 10);
  end.delivered(3);
  EXPECT_EQ(end.small.free_blocks(), blocks - 6);
  end.delivered(3);
  end.delivered(2);
  end.delivered(10);  // was not sent
  EXPECT_EQ(end.small.free_blocks(), blocks - 6);
  end.delivered(9);
  EXPECT_EQ(end.small.free_blocks(), blocks);
}

// RLC UM reports what it has sent.
TEST(PdcpDrbTx, UmKeepsAnSduUntilItWasSent) {
  End end(setup(um_config()));
  const size_t blocks = end.small.free_blocks();
  for (uint32_t i = 0; i < 10; ++i) {
    end.send(bytes_of(i, 10));
  }
  EXPECT_EQ(end.take_all().size(), 10U);
  end.delivered(3);
  EXPECT_EQ(end.small.free_blocks(), blocks - 6);
  end.reestablish(2, plain());
  end.tx_barrier(2);
  end.tick(1);
  EXPECT_EQ(end.small.free_blocks(), blocks);
}

TEST(PdcpDrbTx, AStatusReportConfirmsSdus) {
  End end(setup(am_config()));
  const size_t blocks = end.small.free_blocks();
  for (uint32_t i = 0; i < 10; ++i) {
    end.send(bytes_of(i, 10));
  }
  end.take_all();
  // FMC = 11: never sent
  end.receive(Bytes{0x00, 0, 0, 0, 11});
  EXPECT_EQ(end.small.free_blocks(), blocks - 10);
  end.reestablish(2, plain());
  end.tx_barrier(2);
  end.rx_barrier(2);
  // FMC = 2; 3, 4 and 7 were received, and so were 11 to 18, which do not exist
  end.receive(Bytes{0x00, 0, 0, 0, 2, 0b1100'1000, 0xFF});
  EXPECT_EQ(end.small.free_blocks(), blocks - 8 - 1);  // 0 and 1 are gone; the report is a copy
  end.receive(Bytes{0x00, 0, 0, 0, 9});                // one report for each re-establishment
  EXPECT_EQ(end.small.free_blocks(), blocks - 8 - 1);
  const std::vector<Pdu> pdus = end.take_all();
  EXPECT_EQ(sns(pdus), (std::vector<uint32_t>{2, 5, 6, 8, 9}));
  EXPECT_EQ(numbers_in(pdus, 3), (std::vector<uint32_t>{2, 5, 6, 8, 9}));
  EXPECT_EQ(end.small.free_blocks(), blocks - 5);
  end.delivered(2);  // 3 and 4 go with it
  EXPECT_EQ(end.small.free_blocks(), blocks - 4);
  end.delivered(9);
  EXPECT_EQ(end.small.free_blocks(), blocks);
  end.send(bytes_of(10, 10));
  EXPECT_EQ(sns(end.take_all()), range(10, 11));
}

// FMC = TX_NEXT: the UE has everything.
TEST(PdcpDrbTx, AStatusReportMayConfirmAllSdus) {
  End end(setup(am_config()));
  const size_t blocks = end.small.free_blocks();
  for (uint32_t i = 0; i < 10; ++i) {
    end.send(bytes_of(i, 10));
  }
  end.take_all();
  end.reestablish(2, plain());
  end.tx_barrier(2);
  end.rx_barrier(2);
  end.receive(Bytes{0x00, 0, 0, 0, 10});
  end.send(bytes_of(10, 10));
  EXPECT_EQ(sns(end.take_all()), range(10, 11));
  EXPECT_EQ(end.small.free_blocks(), blocks - 1);
}

// The receiver may pass the barrier first; the report counts for what is sent after ours.
TEST(PdcpDrbTx, AStatusReportMayComeBeforeOurBarrier) {
  for (const bool buffer : {true, false}) {
    End end(setup(am_config()));
    for (uint32_t i = 0; i < 4; ++i) {
      end.send(bytes_of(i, 10));
    }
    end.take_all();
    end.reestablish(2, plain());
    end.rx_barrier(2);
    {
      std::vector<BufferPtr> small, large;
      if (!buffer) {  // for the report: all that is lost is what the bitmap would have saved
        small = end.small.drain();
        large = end.large.drain();
      }
      end.receive(Bytes{0x00, 0, 0, 0, 1, 0b1000'0000});
    }
    end.tx_barrier(2);
    EXPECT_EQ(sns(end.take_all()), buffer ? (std::vector<uint32_t>{1, 3}) : range(1, 4));
  }
}

// --- Re-establishment --------------------------------------------------------------------------

TEST(PdcpDrbTx, NothingLeavesBetweenTheCommandAndTheBarrier) {
  End end(setup(am_config()));
  end.send(bytes_of(0, 10));
  end.pump();
  end.reestablish(2, plain());
  end.send(bytes_of(1, 10));
  EXPECT_EQ(end.pump(), 0U);
  EXPECT_EQ(end.drb().tx.active_epoch(), 1);
  end.tx_barrier(7);  // of nobody
  EXPECT_EQ(end.pump(), 0U);
  end.delivered(0);  // the last one of the old epoch
  end.tx_barrier(2);
  EXPECT_EQ(end.drb().tx.active_epoch(), 2);
  EXPECT_EQ(end.drb().rx.active_epoch(), 1);  // its barrier comes in another ring
  end.pump();
  const std::vector<Pdu> pdus = end.take();
  EXPECT_EQ(end.stale(), 1U);
  ASSERT_EQ(pdus.size(), 1U);
  EXPECT_EQ(pdus[0].epoch, 2);
  EXPECT_EQ(pdus[0].sn, 1U);
  EXPECT_EQ(number_in(pdus[0], 3), 1U);
}

// ran-protocols.md 4.5: AM sends everything again that was not confirmed, with its COUNT, before
// the SDUs that have none. UM starts at 0 with the SDUs that have none.
TEST(PdcpDrbTx, AmSendsAgainAndUmStartsAnew) {
  for (const bool am : {true, false}) {
    End end(setup(am ? am_config() : um_config()));
    for (uint32_t i = 0; i < 6; ++i) {
      end.send(bytes_of(i, 10), i);
    }
    EXPECT_EQ(end.take_all().size(), 6U);
    end.delivered(1);
    for (uint32_t i = 6; i < 9; ++i) {
      end.send(bytes_of(i, 10), i);
    }
    end.reestablish(2, plain());
    end.tx_barrier(2);
    const std::vector<Pdu> pdus = end.take_all();
    EXPECT_EQ(sns(pdus), am ? range(2, 9) : range(0, 3));
    EXPECT_EQ(numbers_in(pdus, am ? 3 : 2), am ? range(2, 9) : range(6, 9));
    EXPECT_EQ(pdus.front().arrival_us, am ? 2U : 6U);  // discardTimer is not restarted
  }
}

// After the barrier RLC is empty (9.5), and it reports a fill only when that changes: the old
// number would stop the DRB for good.
TEST(PdcpDrbTx, TheOldFillEndsWithTheEpoch) {
  End end(setup(am_config()));
  end.send(bytes_of(0, 10));
  EXPECT_EQ(end.pump(), 13U);
  end.fill(kRlcFillTarget);
  end.send(bytes_of(1, 10));
  EXPECT_EQ(end.pump(), 0U);
  end.reestablish(2, plain());
  end.tx_barrier(2);
  EXPECT_EQ(end.pump(), 26U);
}

// 4.5: UM starts at the initial value again, and so does the report of the threshold.
TEST(PdcpDrbTx, UmReportsTheThresholdInEveryEpoch) {
  End::Setup start = setup(um_config());
  start.first_count = pdcp::kCountThreshold - 1;
  for (const bool am : {true, false}) {
    start.config.rlc_am = am;
    End end(start);
    for (uint16_t epoch = 1; epoch <= 3; ++epoch) {
      end.send(bytes_of(epoch, 10));
      end.receive(Bytes{0x8F, 0xFF, 1});  // COUNT = 0xFFEFFFFF
      EXPECT_FALSE(end.take_all().empty());
      // Sender and receiver; COUNT of an AM DRB goes on, and one report is enough.
      EXPECT_EQ(end.sink.thresholds.size(), am ? 2U : 2U * epoch);
      const auto next = static_cast<uint16_t>(epoch + 1);
      end.reestablish(next, plain());
      end.tx_barrier(next);
      end.rx_barrier(next);
    }
  }
}

// A UE that knows the present key only reads everything, whatever key an SDU had before. With a
// small budget most SDUs skip several epochs.
TEST(PdcpDrbTx, SdusOfOlderEpochsGetTheNewKeys) {
  for (const bool integrity : {true, false}) {
    const auto keys = [&](uint16_t epoch) {
      return security(epoch % 2 == 0 ? NeaId::Nea1 : NeaId::Nea2,
                      epoch % 2 == 0 ? NiaId::Nia1 : NiaId::Nia2, integrity,
                      static_cast<uint8_t>(epoch));
    };
    End gnb(setup(am_config(), keys(1)));
    constexpr uint32_t kSdus = 60;
    for (uint32_t i = 0; i < kSdus; ++i) {
      gnb.send(bytes_of(i, 20 + i));
    }
    EXPECT_EQ(gnb.take_all().size(), kSdus);
    for (uint16_t epoch = 2; epoch < 12; ++epoch) {
      gnb.reestablish(epoch, keys(epoch));
      gnb.tx_barrier(epoch);
      gnb.rx_barrier(epoch);
      gnb.pump(epoch % 3 == 0 ? 50 : 700);
      End::Setup other = setup(am_config(), keys(epoch));
      other.side = PdcpSide::Ue;
      End ue(other);
      const std::vector<Pdu> some = gnb.take();
      EXPECT_FALSE(some.empty());
      for (const Pdu& pdu : some) {
        ue.receive(pdu.bytes);
      }
      EXPECT_EQ(ue.sink.sdus.size(), some.size());
      EXPECT_TRUE(ue.sink.failures.empty()) << epoch;
    }
    gnb.reestablish(12, keys(12));
    gnb.tx_barrier(12);
    End::Setup other = setup(am_config(), keys(12));
    other.side = PdcpSide::Ue;
    End last(other);
    for (const Pdu& pdu : gnb.take_all()) {
      last.receive(pdu.bytes);
    }
    ASSERT_EQ(last.sink.sdus.size(), kSdus);
    EXPECT_TRUE(last.sink.failures.empty());
    for (uint32_t i = 0; i < kSdus; ++i) {
      EXPECT_EQ(last.sink.sdus[i].count, i);
      EXPECT_EQ(last.sink.sdus[i].sdu, bytes_of(i, 20 + i));
    }
  }
}

// --- Work in one call ---------------------------------------------------------------------------

End::Setup many(const SecurityConfig& security = plain()) {
  End::Setup start = setup(am_config(), security);
  start.small_blocks = 6000;
  return start;
}

// A UE that is re-established again and again and confirms nothing leaves SDUs with the keys of
// many epochs. From the fourth one on a set has to be made free, which takes several calls.
TEST(PdcpDrbTx, AKeySetIsMadeFreeInSmallSteps) {
  const auto keys = [](uint16_t epoch) {
    return security(NeaId::Nea2, NiaId::Nia2, true, static_cast<uint8_t>(epoch));
  };
  constexpr uint32_t kSdus = 3000, kPdu = 47, kFmc = 400;
  End gnb(many(keys(1)));
  const auto reestablish = [&](uint16_t epoch) {
    gnb.reestablish(epoch, keys(epoch));
    gnb.tx_barrier(epoch);
    gnb.rx_barrier(epoch);
  };
  for (uint32_t i = 0; i < kSdus; ++i) {
    gnb.send(bytes_of(i, 40));
  }
  EXPECT_EQ(gnb.take_all().size(), kSdus);
  constexpr std::pair<uint16_t, uint32_t> kSentAgain[] = {{2, 2100}, {3, 1400}, {4, 600}};
  for (const auto& [epoch, sdus] : kSentAgain) {
    reestablish(epoch);
    uint32_t sent = 0;
    for (int calls = 0; sent < sdus; ++calls) {
      ASSERT_LT(calls, 40);
      EXPECT_LE(gnb.pump((sdus - sent) * kPdu), 200 * kPdu);
      sent += static_cast<uint32_t>(gnb.take().size());
    }
    EXPECT_EQ(sent, sdus);
  }
  reestablish(5);
  EXPECT_EQ(gnb.pump(), 0U);
  EXPECT_TRUE(gnb.drb().tx.work_left());
  // Even now another re-establishment does not come too early.
  reestablish(6);
  EXPECT_EQ(gnb.pump(), 0U);
  // The set with the fewest SDUs is the one of the first 600; two calls have come to about 180. The
  // UE has more than these.
  gnb.receive(Bytes{0x00, 0, 0, kFmc >> 8, kFmc & 0xFF});
  int calls = 1;
  while (gnb.pump(kPdu) == 0) {
    ASSERT_TRUE(gnb.drb().tx.work_left()) << "or the caller would not come again";
    ++calls;
    ASSERT_LT(calls, 10);
  }
  EXPECT_GE(calls, 2);

  End::Setup other = many(keys(6));
  other.side = PdcpSide::Ue;
  other.first_count = kFmc;
  End ue(other);
  for (const Pdu& pdu : gnb.take()) {
    ue.receive(pdu.bytes);
  }
  for (const Pdu& pdu : gnb.take_all()) {
    ue.receive(pdu.bytes);
  }
  EXPECT_TRUE(ue.sink.failures.empty());
  ASSERT_EQ(ue.sink.sdus.size(), kSdus - kFmc);
  for (uint32_t i = kFmc; i < kSdus; ++i) {
    ASSERT_EQ(ue.sink.sdus[i - kFmc].sdu, bytes_of(i, 40));
  }
}

TEST(PdcpDrbTx, BuffersGoBackInSmallSteps) {
  for (const bool barrier : {false, true}) {
    End end(many());
    const size_t blocks = end.small.free_blocks();
    for (uint32_t i = 0; i < 5000; ++i) {
      end.send(bytes_of(i, 4));
    }
    EXPECT_EQ(end.take_all().size(), 5000U);
    end.delivered(4899);
    const size_t first = end.small.free_blocks() - (blocks - 5000);
    EXPECT_GT(first, 500U);
    EXPECT_LT(first, 2000U);
    if (barrier) {  // what RLC has confirmed is not sent again, although some of it is still here
      end.reestablish(2, plain());
      end.tx_barrier(2);
      EXPECT_EQ(sns(end.take_all()), range(4900, 5000));
      end.delivered(4899);  // a Control PDU: nothing new
    } else {
      end.tick(1);
      EXPECT_LT(end.small.free_blocks(), blocks - 100);
      for (uint64_t now = 2; now < 10; ++now) {
        end.tick(now);
      }
    }
    EXPECT_EQ(end.small.free_blocks(), blocks - 100);
    end.delivered(4999);
    EXPECT_EQ(end.small.free_blocks(), blocks);
  }
}

TEST(PdcpDrbTx, ExpiredSdusGoInSmallSteps) {
  End end(many());
  const size_t blocks = end.small.free_blocks();
  for (uint32_t i = 0; i < 5000; ++i) {
    end.send(bytes_of(i, 4), i < 4900 ? 0 : 200'000);
  }
  end.tick(200'000);
  const size_t first = end.small.free_blocks() - (blocks - 5000);
  EXPECT_GT(first, 500U);
  EXPECT_LT(first, 2000U);
  std::vector<Pdu> pdus;
  for (int calls = 0; pdus.empty() && calls < 10; ++calls) {
    end.pump();
    pdus = end.take();
  }
  EXPECT_EQ(number_in(pdus.at(0), 3), 4900U);  // no expired one is sent
  EXPECT_EQ(pdus.at(0).sn, 0U);
}

// 9.5: the barrier of a refresh that a re-establishment made void never comes, or comes too late.
TEST(PdcpDrbTx, TheNewerCommandMakesTheOlderOneVoid) {
  End end(setup(am_config()));
  end.send(bytes_of(0, 10));
  end.reestablish(2, plain());
  end.reestablish(3, plain());
  end.tx_barrier(3);
  EXPECT_EQ(end.drb().tx.active_epoch(), 3);
  EXPECT_EQ(end.pump(), 13U);
  end.tx_barrier(2);
  EXPECT_EQ(end.drb().tx.active_epoch(), 3);
  end.rx_barrier(3);

  end.reestablish(4, plain());
  end.reestablish(5, plain());
  end.tx_barrier(4);
  EXPECT_EQ(end.drb().tx.active_epoch(), 4);
  EXPECT_EQ(end.pump(), 0U);  // one is still to come
  end.tx_barrier(5);
  EXPECT_EQ(end.pump(), 13U);
}

// TS 38.323 5.4.1: the first PDU after the re-establishment, with everything that was received.
TEST(PdcpDrbTx, TheStatusReportGoesFirst) {
  PdcpConfig config = am_config();
  config.status_report_required = true;
  End end(setup(config));
  end.send(bytes_of(0, 10));
  EXPECT_EQ(end.pump(), 13U);  // none after the setup
  for (const uint32_t sn : {0U, 1U, 3U, 4U, 12U}) {
    end.receive(Bytes{0x80, 0, static_cast<uint8_t>(sn), 9});
  }
  end.reestablish(2, plain());
  end.tx_barrier(2);
  EXPECT_EQ(end.pump(), 0U);  // the receiver is not there yet
  end.rx_barrier(2);
  EXPECT_EQ(end.pump(), 7U + 13U);
  std::vector<Pdu> pdus = end.take();
  ASSERT_EQ(pdus.size(), 2U);
  // RX_DELIV = 2; 3, 4 and 12 are there
  EXPECT_EQ(pdus[0].bytes, (Bytes{0x00, 0, 0, 0, 2, 0b1100'0000, 0b0100'0000}));
  EXPECT_EQ(pdus[0].sn, 0x3FFFFU);
  EXPECT_EQ(pdus[1].sn, 0U);
  end.delivered(pdus[0].sn);
  EXPECT_EQ(end.pump(), 0U);

  // The receiver may be the first one, too.
  end.reestablish(3, plain());
  end.rx_barrier(3);
  EXPECT_EQ(end.pump(), 0U);
  end.tx_barrier(3);
  end.pump();
  pdus = end.take();
  ASSERT_EQ(pdus.size(), 2U);
  EXPECT_EQ(pdus[0].bytes[0], 0x00);
}

TEST(PdcpDrbTx, AMissingBufferCostsOnlyTheStatusReport) {
  PdcpConfig config = am_config();
  config.status_report_required = true;
  End end(setup(config));
  end.send(bytes_of(0, 10));
  end.reestablish(2, plain());
  end.tx_barrier(2);
  end.rx_barrier(2);
  const std::vector<BufferPtr> small = end.small.drain(), large = end.large.drain();
  EXPECT_EQ(end.pump(), 13U);
}

TEST(PdcpDrbTxDeathTest, CommandsThatCannotBe) {
  End end(setup(am_config(), security(NeaId::Nea2, NiaId::Nia2, true, 1)));
  EXPECT_DEATH(end.reestablish(1, security(NeaId::Nea2, NiaId::Nia2, true, 2)), "epochs go up");
  EXPECT_DEATH(end.reestablish(2, security(NeaId::Nea2, NiaId::Nia2, false, 2)), "mac_bytes");
  end.reestablish(2, security(NeaId::Nea2, NiaId::Nia2, true, 2));
  end.reestablish(3, security(NeaId::Nea2, NiaId::Nia2, true, 3));
  EXPECT_DEATH(end.reestablish(4, security(NeaId::Nea2, NiaId::Nia2, true, 4)), "third");
}

}  // namespace
}  // namespace gstack::ran::test
