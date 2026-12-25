#include "ran/mac/harq/harq_entity.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <memory>
#include <random>
#include <vector>

#include "common/buffer/pool.h"
#include "tests/common/rt_guard/require.h"

GSTACK_REQUIRE_RT_GUARD();

namespace gstack::ran {
namespace {

using AckState = HarqEntity::AckState;
using phy::DetState;

constexpr Rnti kRnti = 0x4601;
constexpr HarqEntity::PuschState kDtx{DetState::Dtx, false, false};
constexpr HarqEntity::PuschState kNotProcessed{DetState::NotProcessed, false, false};
constexpr HarqEntity::PuschState kFailed{DetState::Present, false, false};
constexpr HarqEntity::PuschState kCutShort{DetState::Present, false, true};
constexpr HarqEntity::PuschState kOk{DetState::Present, true, false};

HarqTb tb_of(uint32_t bytes) {
  HarqTb tb{};
  tb.size_bytes = bytes;
  return tb;
}

class HarqEntityTest : public testing::Test {
 protected:
  HarqEntityTest() { entity.open(kRnti, 16, 16, 4); }

  // The DL slot n and the UL slot n + 8 of the sequence of transmissions in a test
  SlotPoint dl_slot() { return slot_point(10 * n_); }
  SlotPoint ul_slot() { return slot_point(10 * n_ + 8); }

  HarqTx start_ul(uint8_t id = 0) {
    ++n_;
    const rt::RtScope scope;
    return entity.start_ul(id, dl_slot(), ul_slot(), tb_of(100));
  }
  HarqTx repeat_ul(uint8_t id = 0) {
    ++n_;
    const rt::RtScope scope;
    return entity.repeat_ul(id, dl_slot(), ul_slot());
  }
  HarqTx start_dl(uint8_t id = 0) {
    ++n_;
    const rt::RtScope scope;
    return entity.start_dl(id, dl_slot(), tb_of(100));
  }
  HarqTx repeat_dl(uint8_t id = 0) {
    ++n_;
    const rt::RtScope scope;
    return entity.repeat_dl(id, dl_slot());
  }

  HarqReleaseQueue releases;
  HarqEntity entity{{HarqOwner::Kind::Ue, 0}, releases};
  int64_t n_ = 0;
};

// --- UL: the table of DetState in ran-protocols.md 2.3, row by row -----------------------------

struct UlRow {
  const char* name;
  std::vector<HarqEntity::PuschState> before;  // results of the transmissions before
  HarqEntity::PuschState result;
  uint8_t rv;  // of the next transmission
  bool new_data;
  Olla olla;
};

class UlTable : public HarqEntityTest, public testing::WithParamInterface<UlRow> {};

TEST_P(UlTable, NextTransmission) {
  const UlRow& row = GetParam();
  HarqTx tx = start_ul();
  const bool ndi = tx.ndi;
  EXPECT_EQ(tx.rv, 0);
  EXPECT_TRUE(tx.new_data);
  for (const auto& result : row.before) {
    entity.on_pusch(0, result);
    tx = repeat_ul();
  }
  const HarqEntity::Step step = entity.on_pusch(0, row.result);
  EXPECT_EQ(step.olla, row.olla);
  EXPECT_FALSE(step.given_up);
  EXPECT_EQ(entity.ul_repeat(), 1);
  EXPECT_EQ(entity.ul_free(), 0xFFFE);
  tx = repeat_ul();
  EXPECT_EQ(tx.ndi, ndi);
  EXPECT_EQ(tx.rv, row.rv);
  EXPECT_EQ(tx.new_data, row.new_data);
  EXPECT_EQ(releases.size(), 0U);
}

INSTANTIATE_TEST_SUITE_P(
    Rows, UlTable,
    testing::Values(
        // No PUSCH, first transmission of the TB: RV 0, new_data
        UlRow{"DtxFirst", {}, kDtx, 0, true, Olla::None},
        UlRow{"DtxAgain", {kDtx, kDtx}, kDtx, 0, true, Olla::None},
        // No PUSCH in a repetition: the same RV, so that the LLRs in L1 stay
        UlRow{"DtxAfterOne", {kFailed}, kDtx, 2, false, Olla::None},
        UlRow{"DtxAfterTwo", {kFailed, kFailed}, kDtx, 3, false, Olla::None},
        UlRow{"DtxAfterThree", {kFailed, kFailed, kFailed}, kDtx, 1, false, Olla::None},
        // L1 did not look: like Dtx
        UlRow{"NotProcessedFirst", {}, kNotProcessed, 0, true, Olla::None},
        UlRow{"NotProcessedAfterOne", {kFailed}, kNotProcessed, 2, false, Olla::None},
        UlRow{"NotProcessedAfterDtx", {kDtx}, kNotProcessed, 0, true, Olla::None},
        // CRC error: the RVs go on; OLLA takes the first transmission only
        UlRow{"FailedFirst", {}, kFailed, 2, false, Olla::Nack},
        UlRow{"FailedSecond", {kFailed}, kFailed, 3, false, Olla::None},
        UlRow{"FailedThird", {kFailed, kFailed}, kFailed, 1, false, Olla::None},
        // "First" is the first one that L1 has received
        UlRow{"FailedAfterDtx", {kDtx}, kFailed, 2, false, Olla::Nack},
        // deadline_hit and PoolExhausted: the LLRs are kept, the link has no part in it
        UlRow{"CutShortFirst", {}, kCutShort, 2, false, Olla::None},
        UlRow{"CutShortSecond", {kCutShort}, kCutShort, 3, false, Olla::None}),
    [](const auto& row) { return row.param.name; });

TEST_F(HarqEntityTest, UlDelivered) {
  start_ul();
  const HarqEntity::Step step = entity.on_pusch(0, kOk);
  EXPECT_EQ(step.olla, Olla::Ack);
  EXPECT_FALSE(step.given_up);
  EXPECT_EQ(entity.ul_free(), 0xFFFF);
  EXPECT_EQ(releases.size(), 0U);

  start_ul();
  entity.on_pusch(0, kFailed);
  repeat_ul();
  EXPECT_EQ(entity.on_pusch(0, kOk).olla, Olla::None);
}

// 2.3: 4 transmissions; Dtx and NotProcessed are not counted, deadline_hit and PoolExhausted are.
TEST_F(HarqEntityTest, UlGivesUpAfterFourThatCount) {
  start_ul(3);
  const std::array results = {kFailed, kDtx,    kDtx,      kDtx,          kDtx,
                              kDtx,    kFailed, kCutShort, kNotProcessed, kDtx};
  for (const auto& result : results) {
    EXPECT_FALSE(entity.on_pusch(3, result).given_up);
    repeat_ul(3);
  }
  EXPECT_TRUE(entity.on_pusch(3, kFailed).given_up);
  EXPECT_EQ(entity.ul_free(), 0xFFFF);
  phy::UlTtiRequest request{};
  releases.fill(request);
  ASSERT_EQ(request.harq_release.size(), 1U);
  EXPECT_EQ(request.harq_release[0].rnti, kRnti);
  EXPECT_EQ(request.harq_release[0].harq_mask, 1U << 3);
}

TEST_F(HarqEntityTest, UlGivesUpAfterFourNotProcessedInARow) {
  start_ul();
  for (int i = 0; i < 3; ++i) {
    EXPECT_FALSE(entity.on_pusch(0, kNotProcessed).given_up);
    repeat_ul();
  }
  EXPECT_FALSE(entity.on_pusch(0, kDtx).given_up);  // starts the count again
  for (int i = 0; i < 3; ++i) {
    repeat_ul();
    EXPECT_FALSE(entity.on_pusch(0, kNotProcessed).given_up);
  }
  repeat_ul();
  EXPECT_TRUE(entity.on_pusch(0, kNotProcessed).given_up);
  EXPECT_TRUE(releases.is_pending(kRnti));
}

// --- DL ----------------------------------------------------------------------------------------

struct DlRow {
  const char* name;
  std::vector<AckState> before;
  AckState result;
  uint8_t rv;
  Olla olla;
};

class DlTable : public HarqEntityTest, public testing::WithParamInterface<DlRow> {};

TEST_P(DlTable, NextTransmission) {
  const DlRow& row = GetParam();
  HarqTx tx = start_dl();
  const bool ndi = tx.ndi;
  EXPECT_EQ(tx.rv, 0);
  EXPECT_TRUE(tx.new_data);
  for (const AckState result : row.before) {
    entity.on_ack(0, result, true);
    tx = repeat_dl();
  }
  const HarqEntity::Step step = entity.on_ack(0, row.result, true);
  EXPECT_EQ(step.olla, row.olla);
  EXPECT_FALSE(step.given_up);
  EXPECT_EQ(entity.dl_repeat(), 1);
  tx = repeat_dl();
  EXPECT_EQ(tx.ndi, ndi);
  EXPECT_EQ(tx.rv, row.rv);
  EXPECT_FALSE(tx.new_data);
}

constexpr AckState N = AckState::Nack, D = AckState::Dtx, X = AckState::NotProcessed;
INSTANTIATE_TEST_SUITE_P(Rows, DlTable,
                         testing::Values(DlRow{"NackFirst", {}, N, 2, Olla::Nack},
                                         DlRow{"NackSecond", {N}, N, 3, Olla::None},
                                         DlRow{"NackThird", {N, N}, N, 1, Olla::None},
                                         DlRow{"DtxFirst", {}, D, 0, Olla::None},
                                         DlRow{"DtxAfterNacks", {N, N}, D, 0, Olla::None},
                                         DlRow{"NackAfterDtx", {D}, N, 2, Olla::None},
                                         DlRow{"NotProcessedFirst", {}, X, 0, Olla::None},
                                         DlRow{"NotProcessedAfterNack", {N}, X, 0, Olla::None}),
                         [](const auto& row) { return row.param.name; });

TEST_F(HarqEntityTest, DlGivesUp) {
  start_dl();
  for (const AckState result : {N, D, N, X, N, D}) {
    EXPECT_FALSE(entity.on_ack(0, result, true).given_up);
    repeat_dl();
  }
  EXPECT_TRUE(entity.on_ack(0, N, true).given_up);
  EXPECT_EQ(entity.dl_free(), 0xFFFF);
  EXPECT_EQ(releases.size(), 0U);  // L1 has no DL HARQ
}

// The NDI of the next TB would not be new to a UE that has missed every DCI of this one. NACKs that
// may only fill the place of a missed DCI are no proof that it has not: twice as many are needed,
// and the RVs go round.
TEST_F(HarqEntityTest, DlKeepsATbThatTheUeMayNotKnow) {
  constexpr std::array<uint8_t, 4> kRvs = {0, 2, 3, 1};
  HarqTx tx = start_dl();
  for (size_t i = 0; i < 7; ++i) {
    EXPECT_EQ(tx.rv, kRvs[i % 4]);
    EXPECT_TRUE(tx.ndi);
    EXPECT_FALSE(entity.on_ack(0, N, false).given_up) << i;
    tx = repeat_dl();
  }
  EXPECT_TRUE(entity.on_ack(0, N, false).given_up);

  // Only NACKs count.
  start_dl();
  for (int i = 0; i < 7; ++i) {
    for (const AckState result : {N, D, X}) {
      EXPECT_FALSE(entity.on_ack(0, result, false).given_up) << i;
      repeat_dl();
    }
  }
  EXPECT_TRUE(entity.on_ack(0, N, false).given_up);

  // A proof that comes after the fourth ends it at once.
  start_dl();
  for (int i = 0; i < 5; ++i) {
    EXPECT_FALSE(entity.on_ack(0, N, false).given_up);
    repeat_dl();
  }
  EXPECT_TRUE(entity.on_ack(0, N, true).given_up);

  // One proof is enough, whenever it comes.
  start_dl();
  EXPECT_FALSE(entity.is_dl_dci_proven(0));
  EXPECT_FALSE(entity.on_ack(0, N, true).given_up);
  EXPECT_TRUE(entity.is_dl_dci_proven(0));
  for (int i = 0; i < 2; ++i) {
    repeat_dl();
    EXPECT_FALSE(entity.on_ack(0, N, false).given_up);
    EXPECT_TRUE(entity.is_dl_dci_proven(0));
  }
  repeat_dl();
  EXPECT_TRUE(entity.on_ack(0, N, false).given_up);

  // L1 did not look: nothing is known of the UE.
  start_dl();
  for (int i = 1; i <= 12; ++i) {
    const HarqEntity::Step step = entity.on_ack(0, X, false);
    EXPECT_FALSE(step.given_up);
    EXPECT_EQ(step.not_processed, i % 4 == 0);
    repeat_dl();
  }
}

// 2.10: the UE has empty buffers and keeps its NDIs. DL TBs without an ACK come again with the same
// NDI and RV 0, whatever state they were in; UL starts with new TBs.
TEST_F(HarqEntityTest, TimingLoss) {
  AlignedVector<std::byte> memory(BufferPool::required_bytes(128, 1));
  const auto pool = std::move(BufferPool::create("tb", 128, 1, memory).value());
  pool->bind_owner();
  const HarqTx waiting = start_dl(1);
  entity.set_dl_block(1, pool->try_acquire());
  start_dl(2);
  entity.on_ack(2, AckState::Ack, true);
  const HarqTx to_repeat = start_dl(3);
  entity.on_ack(3, N, true);
  const HarqTx ul = start_ul(4);
  const uint32_t life = entity.life();
  const uint32_t seq = entity.dl_seq(1);
  {
    const rt::RtScope scope;
    entity.release_ul_and_repeat_dl();
  }
  EXPECT_NE(entity.life(), life);
  EXPECT_NE(entity.dl_seq(1), seq);
  EXPECT_EQ(entity.dl_repeat(), 1U << 1 | 1U << 3);
  EXPECT_EQ(entity.dl_free(), 0xFFFF & ~(1U << 1 | 1U << 3));
  EXPECT_EQ(entity.ul_free(), 0xFFFF);
  phy::UlTtiRequest request{};
  releases.fill(request);
  ASSERT_EQ(request.harq_release.size(), 1U);
  EXPECT_EQ(request.harq_release[0].harq_mask, 0xFFFF);

  EXPECT_FALSE(pool->try_acquire());  // the block is still there
  HarqTx tx = repeat_dl(1);
  EXPECT_EQ(tx.ndi, waiting.ndi);
  EXPECT_EQ(tx.rv, 0);
  EXPECT_FALSE(tx.new_data);
  EXPECT_EQ(entity.on_ack(1, AckState::Ack, true).olla, Olla::None);  // it may have combined two
  tx = repeat_dl(3);
  EXPECT_EQ(tx.ndi, to_repeat.ndi);
  EXPECT_EQ(tx.rv, 0);
  EXPECT_NE(start_ul(4).ndi, ul.ndi);
}

// A UE by TS 38.321 V17.15.0 5.3.2.2 and results that fit what it has received, in any order, with
// lost slots and timing losses in between: whenever a TB starts, the UE has the NDI of the one
// before in this process, unless it has missed that one 8 times and more.
TEST_F(HarqEntityTest, NoDlTbUnderAnOldNdi) {
  std::mt19937 random(11);
  const auto one_in = [&](uint32_t n) { return random() % n == 0; };
  bool ue_ndi = false;
  bool gnb_ndi = false;
  uint32_t n_tbs = 0;
  uint32_t n_given_up = 0;
  uint32_t n_missed = 0;  // DCIs of the TB
  for (int i = 0; i < 300'000; ++i) {
    HarqTx tx{};
    if (entity.dl_repeat() != 0) {
      tx = repeat_dl();
      ASSERT_EQ(tx.ndi, gnb_ndi);
    } else {
      if (n_missed < kMaxUnprovenTx) {
        ASSERT_EQ(ue_ndi, gnb_ndi) << i;
      }
      n_missed = 0;
      tx = start_dl();
      ASSERT_NE(tx.ndi, gnb_ndi);
      gnb_ndi = tx.ndi;
      ++n_tbs;
    }
    if (one_in(10)) {
      entity.on_dl_lost(dl_slot());
      continue;
    }
    const bool received = !one_in(2);
    if (received) ue_ndi = tx.ndi;
    n_missed += received ? 0U : 1U;
    if (one_in(20)) {
      entity.release_ul_and_repeat_dl();
      continue;
    }
    // Without the DCI there is no ACK, and a NACK is only the filling of a gap.
    const uint32_t kind = static_cast<uint32_t>(random() % (received ? 12 : 3));
    const AckState result = kind == 0 ? D : kind == 1 ? X : kind == 11 ? AckState::Ack : N;
    n_given_up += entity.on_ack(0, result, received && one_in(2)).given_up ? 1U : 0U;
  }
  EXPECT_GT(n_tbs, 10'000U);
  EXPECT_GT(n_given_up, 1000U);
}

TEST_F(HarqEntityTest, NdiTogglesWithEveryTb) {
  // TS 38.321 V17.15.0 5.12: the UE starts with 0, so 1 is a new TB.
  EXPECT_TRUE(start_dl().ndi);
  entity.on_ack(0, AckState::Ack, true);
  EXPECT_FALSE(start_dl().ndi);
  entity.on_ack(0, AckState::Ack, true);
  EXPECT_TRUE(start_dl(1).ndi);
  EXPECT_TRUE(start_ul(1).ndi);
  entity.on_pusch(1, kOk);
  EXPECT_FALSE(start_ul(1).ndi);
}

// 2.3: the DCI and the PDSCH were not on the air. Same NDI, RV 0, not counted, and at once.
TEST_F(HarqEntityTest, LostDlSlot) {
  const HarqTx first = start_dl();
  entity.on_ack(0, N, true);
  repeat_dl();
  start_dl(1);
  const uint32_t seq0 = entity.dl_seq(0);
  const uint32_t seq1 = entity.dl_seq(1);
  {
    const rt::RtScope scope;
    entity.on_dl_lost(slot_point(20));
  }
  EXPECT_EQ(entity.dl_repeat(), 1);  // process 1 was in another slot
  EXPECT_NE(entity.dl_seq(0), seq0);
  EXPECT_EQ(entity.dl_seq(1), seq1);
  const HarqTx again = repeat_dl();
  EXPECT_EQ(again.ndi, first.ndi);
  EXPECT_EQ(again.rv, 0);
  // Only the first NACK has counted.
  for (int i = 0; i < 2; ++i) {
    EXPECT_FALSE(entity.on_ack(0, N, true).given_up);
    repeat_dl();
  }
  EXPECT_TRUE(entity.on_ack(0, N, true).given_up);
}

// A TB that was never on the air is still a first transmission for OLLA.
TEST_F(HarqEntityTest, LostDlSlotAndOlla) {
  start_dl();
  entity.on_dl_lost(dl_slot());
  repeat_dl();
  EXPECT_EQ(entity.on_ack(0, AckState::Ack, true).olla, Olla::Ack);
}

TEST_F(HarqEntityTest, LostGrant) {
  start_ul(0);
  EXPECT_FALSE(entity.grant_lost(0));
  entity.on_dl_lost(dl_slot());
  EXPECT_TRUE(entity.grant_lost(0));
  EXPECT_EQ(entity.ul_repeat(), 0);  // the CrcEntry still comes
  entity.on_pusch(0, kDtx);
  const HarqTx tx = repeat_ul(0);
  EXPECT_FALSE(entity.grant_lost(0));
  EXPECT_EQ(tx.rv, 0);
  EXPECT_TRUE(tx.new_data);
}

// 2.12, RlcMaxRetx: processes go, NDIs stay
TEST_F(HarqEntityTest, ReleaseAllKeepsNdi) {
  const bool dl_ndi = start_dl(5).ndi;
  const bool ul_ndi = start_ul(6).ndi;
  const uint32_t life = entity.life();
  {
    const rt::RtScope scope;
    entity.release_all();
  }
  EXPECT_NE(entity.life(), life);
  EXPECT_EQ(entity.dl_free(), 0xFFFF);
  EXPECT_EQ(entity.ul_free(), 0xFFFF);
  EXPECT_EQ(entity.rnti(), kRnti);
  phy::UlTtiRequest request{};
  releases.fill(request);
  ASSERT_EQ(request.harq_release.size(), 1U);
  EXPECT_EQ(request.harq_release[0].harq_mask, 0xFFFF);
  EXPECT_NE(start_dl(5).ndi, dl_ndi);
  EXPECT_NE(start_ul(6).ndi, ul_ndi);
}

// After a Msg3 with the C-RNTI MAC CE (TS 38.321 V17.15.0 5.4.2.1): process 0 waits for a result,
// waits for its repetition, or is free. The others go on.
TEST_F(HarqEntityTest, ReleaseOneUlProcess) {
  for (const int state : {0, 1, 2}) {
    const uint16_t free_before = entity.ul_free();
    const HarqTx old = start_ul(0);
    if (state == 1) entity.on_pusch(0, kFailed);
    if (state == 2) entity.on_pusch(0, kOk);
    const HarqTx other = start_ul(5);
    const uint32_t seq = entity.ul_seq(0);
    const uint32_t other_seq = entity.ul_seq(5);
    const uint32_t life = entity.life();
    const SlotPoint slot_of_other = ul_slot();
    {
      const rt::RtScope scope;
      entity.release_ul(0);
    }
    EXPECT_EQ(entity.ul_free(), free_before & ~(1U << 5));
    EXPECT_EQ(entity.ul_repeat(), 0);
    EXPECT_NE(entity.ul_seq(0), seq);
    EXPECT_EQ(entity.ul_seq(5), other_seq);
    EXPECT_EQ(entity.life(), life);
    EXPECT_TRUE(entity.awaits_pusch(slot_of_other));
    phy::UlTtiRequest request{};
    releases.fill(request);
    ASSERT_EQ(request.harq_release.size(), 1U);
    EXPECT_EQ(request.harq_release[0].rnti, kRnti);
    EXPECT_EQ(request.harq_release[0].harq_mask, 1U);

    const HarqTx next = start_ul(0);
    EXPECT_NE(next.ndi, old.ndi);
    EXPECT_EQ(next.rv, 0);
    EXPECT_TRUE(next.new_data);
    EXPECT_FALSE(entity.on_pusch(0, kOk).given_up);
    entity.on_pusch(5, kFailed);
    EXPECT_EQ(repeat_ul(5).ndi, other.ndi);
    entity.on_pusch(5, kOk);
  }
}

// Process 0 after a Msg3 with the C-RNTI MAC CE, with a UE by TS 38.321 V17.15.0 5.4.2.1: a grant
// is a new TB if its NDI differs from the last one that the UE has seen in the process; else it
// repeats what is in the buffer, here Msg3. The UE has or has not received the grant of the old TB,
// the next DCIs reach it or not, and the gNB hears a repeated Msg3 as a CRC error or not at all.
// Of two DCIs in a row that arrive one is a new TB, so the process never gets stuck.
TEST_F(HarqEntityTest, NdiAfterMsg3) {
  for (const bool old_grant_received : {false, true}) {
    for (const bool msg3_heard : {false, true}) {
      for (const bool timing_lost : {false, true}) {
        for (uint32_t received = 0; received < 64; ++received) {
          entity.reset(kRnti);
          bool ue_ndi = false;
          const HarqTx old = start_ul(0);
          if (old_grant_received) ue_ndi = old.ndi;
          entity.on_pusch(0, kDtx);  // not heard in both cases
          if (timing_lost) entity.release_ul_and_repeat_dl();
          entity.release_ul(0);

          int n_in_a_row = 0;
          bool delivered = false;
          for (int i = 0; !delivered; ++i) {
            // After the six slots of the pattern every DCI arrives.
            const bool arrives = i >= 6 || (received >> i & 1U) != 0;
            const HarqTx tx = (entity.ul_repeat() & 1U) != 0 ? repeat_ul(0) : start_ul(0);
            if (!arrives) {
              entity.on_pusch(0, kDtx);
              n_in_a_row = 0;
              continue;
            }
            ++n_in_a_row;
            delivered = tx.ndi != ue_ndi;
            ue_ndi = tx.ndi;
            const HarqEntity::Step step = entity.on_pusch(0, delivered    ? kOk
                                                             : msg3_heard ? kFailed
                                                                          : kDtx);
            EXPECT_EQ(step.olla, delivered ? Olla::Ack : Olla::None);
            ASSERT_LE(n_in_a_row, 2) << received;
          }
        }
      }
    }
  }
}

// The scheduler gives up a TB that L1 has never heard: the UE has missed its grant, or has sent the
// TB in vain. In either case it must not repeat the TB before, which was delivered. A TB that it
// has kept comes once at the most, and then the new ones go on.
TEST_F(HarqEntityTest, UnheardTbIsFollowedWithItsNdi) {
  constexpr uint8_t kId = 3;
  for (const bool grant_received : {false, true}) {
    for (const bool looked_at :
         {false, true}) {  // whether L1 has looked for the PUSCHs that follow
      for (uint32_t received = 0; received < 64; ++received) {
        entity.reset(kRnti);
        bool ue_ndi = start_ul(kId).ndi;
        entity.on_pusch(kId, kOk);
        enum class Buffer { Delivered, Unheard } buffer = Buffer::Delivered;
        const HarqTx old = start_ul(kId);
        if (grant_received) {
          ue_ndi = old.ndi;
          buffer = Buffer::Unheard;
        }
        entity.on_pusch(kId, kDtx);
        {
          const rt::RtScope scope;
          entity.release_unheard_ul(kId);
        }
        EXPECT_TRUE((entity.ul_free() >> kId & 1U) != 0);
        int n_missed = 0;
        for (int i = 0; i < 8; ++i) {
          const bool arrives = i >= 6 || (received >> i & 1U) != 0;
          const HarqTx tx = (entity.ul_repeat() >> kId & 1U) != 0 ? repeat_ul(kId) : start_ul(kId);
          if (!arrives) {
            entity.on_pusch(kId, looked_at ? kDtx : kNotProcessed);
            ++n_missed;
            continue;
          }
          // Four of these in a row end a TB, too, and then the NDI toggles (2.3). Only a UE that
          // has missed all four DCIs repeats the TB before.
          if (!looked_at && n_missed >= 4) {
            entity.on_pusch(kId, kOk);
            break;
          }
          n_missed = 0;
          const bool is_new = tx.ndi != ue_ndi;
          EXPECT_TRUE(is_new || buffer == Buffer::Unheard) << received << ", grant " << i;
          ue_ndi = tx.ndi;
          buffer = Buffer::Delivered;
          entity.on_pusch(kId, kOk);
        }
        EXPECT_TRUE((entity.ul_free() >> kId & 1U) != 0);
      }
    }
  }
}

// timeAlignmentTimer: that of the gNB may expire before that of the UE, whose buffer is still full
// then. The UE has or has not received the grant of the TB that was on its way. As after Msg3, of
// two DCIs in a row that arrive one is a new TB; with an empty buffer it is the first one.
TEST_F(HarqEntityTest, TimingLossAtTheGnbFirst) {
  constexpr uint8_t kId = 5;
  for (const bool old_grant_received : {false, true}) {
    for (const bool buffer_full : {false, true}) {
      for (const bool repetition_heard : {false, true}) {
        for (uint32_t received = 0; received < 64; ++received) {
          entity.reset(kRnti);
          bool ue_ndi = start_ul(kId).ndi;
          entity.on_pusch(kId, kOk);
          const HarqTx old = start_ul(kId);
          if (old_grant_received) ue_ndi = old.ndi;
          entity.release_ul_and_repeat_dl();

          bool full = buffer_full;
          int n_in_a_row = 0;
          bool delivered = false;
          for (int i = 0; !delivered; ++i) {
            const bool arrives = i >= 6 || (received >> i & 1U) != 0;
            const HarqTx tx =
                (entity.ul_repeat() >> kId & 1U) != 0 ? repeat_ul(kId) : start_ul(kId);
            if (!arrives) {
              entity.on_pusch(kId, kDtx);
              n_in_a_row = 0;
              continue;
            }
            ++n_in_a_row;
            delivered = !full || tx.ndi != ue_ndi;
            full = true;
            ue_ndi = tx.ndi;
            entity.on_pusch(kId, delivered ? kOk : repetition_heard ? kFailed : kDtx);
            ASSERT_LE(n_in_a_row, buffer_full ? 2 : 1) << received;
          }
        }
      }
    }
  }
  // A process whose last PUSCH was heard is not in doubt.
  entity.reset(kRnti);
  start_ul(kId);
  entity.on_pusch(kId, kFailed);
  repeat_ul(kId);
  entity.release_ul_and_repeat_dl();
  start_ul(kId);
  EXPECT_FALSE(entity.on_pusch(kId, kDtx).given_up);
}

// In doubt the UE can deliver a TB that the gNB has given up: L1 did not look at the PUSCH with A,
// the grant of B did not arrive, and that of C has the NDI of A. The UE repeats A, and that is the
// first time it is heard. From there on both know the NDI.
TEST_F(HarqEntityTest, TbInDoubtComesTwoGrantsLater) {
  start_ul(0);
  entity.release_ul_and_repeat_dl();
  const HarqTx a = start_ul(0);
  EXPECT_TRUE(entity.on_pusch(0, {phy::DetState::NotProcessed, false, false}).given_up);
  EXPECT_NE(start_ul(0).ndi, a.ndi);
  EXPECT_TRUE(entity.on_pusch(0, kDtx).given_up);
  const HarqTx c = start_ul(0);
  EXPECT_EQ(c.ndi, a.ndi);
  EXPECT_TRUE(c.new_data);  // L1 combines nothing with the PUSCHs before
  EXPECT_FALSE(entity.on_pusch(0, kOk).given_up);
  EXPECT_NE(start_ul(0).ndi, c.ndi);
  EXPECT_FALSE(entity.on_pusch(0, kDtx).given_up);
}

// Once a PUSCH was heard, HARQ goes on as usual, and so does the next TB after a release.
TEST_F(HarqEntityTest, NoDoubtAboutAnNdiThatWasHeard) {
  start_ul(0);
  entity.on_pusch(0, kFailed);
  entity.release_ul(0);
  start_ul(0);
  EXPECT_FALSE(entity.on_pusch(0, kDtx).given_up);
  repeat_ul(0);
  EXPECT_FALSE(entity.on_pusch(0, kFailed).given_up);

  // In doubt: one transmission for each TB, until one is heard.
  entity.reset(kRnti);
  start_ul(0);
  entity.release_ul(0);
  start_ul(0);
  EXPECT_TRUE(entity.on_pusch(0, kDtx).given_up);
  start_ul(0);
  const HarqEntity::Step step = entity.on_pusch(0, kFailed);
  EXPECT_TRUE(step.given_up);
  EXPECT_EQ(step.olla, Olla::None);
  start_ul(0);
  EXPECT_FALSE(entity.on_pusch(0, kFailed).given_up);
}

TEST_F(HarqEntityTest, ResetStartsOver) {
  EXPECT_TRUE(start_dl().ndi);
  EXPECT_TRUE(start_ul().ndi);
  entity.reset(kRnti + 1);
  EXPECT_EQ(entity.rnti(), kRnti + 1);
  EXPECT_TRUE(releases.is_pending(kRnti));
  EXPECT_FALSE(releases.is_pending(kRnti + 1));
  EXPECT_FALSE(entity.last_ul_slot().has_value());
  EXPECT_TRUE(start_dl().ndi);
  EXPECT_TRUE(start_ul().ndi);
}

TEST_F(HarqEntityTest, CloseAndOpenAgain) {
  start_dl();
  const uint32_t seq = entity.dl_seq(0);
  entity.close();
  EXPECT_TRUE(releases.is_pending(kRnti));
  EXPECT_EQ(entity.dl_free(), 0);
  entity.open(kRnti + 2, kDefaultDlProcesses, 16, 4);
  EXPECT_EQ(entity.dl_free(), 0xFF);
  start_dl();
  EXPECT_NE(entity.dl_seq(0), seq);  // no result of the old UE fits the new one
  entity.set_processes(16, 16);
  EXPECT_EQ(entity.dl_free(), 0xFFFE);
}

// The TC-RNTI has become a C-RNTI: a release would hit the new owner.
TEST_F(HarqEntityTest, CloseBoundReleasesNothing) {
  HarqEntity access({HarqOwner::Kind::RandomAccess, 0}, releases);
  access.open(kRnti + 9, 1, 1, 4);
  EXPECT_EQ(access.ul_free(), 1);
  access.close_bound();
  EXPECT_EQ(releases.size(), 0U);
  access.open(kRnti + 10, 1, 1, 4);
  access.close();
  phy::UlTtiRequest request{};
  releases.fill(request);
  ASSERT_EQ(request.harq_release.size(), 1U);
  EXPECT_EQ(request.harq_release[0].harq_mask, 1U);
}

TEST_F(HarqEntityTest, OldestRepetitionFirst) {
  EXPECT_FALSE(entity.oldest_dl_repeat().has_value());
  for (const uint8_t id : {uint8_t{7}, uint8_t{2}, uint8_t{9}}) start_dl(id);
  entity.on_ack(9, N, true);
  EXPECT_EQ(entity.oldest_dl_repeat(), 9);
  entity.on_ack(2, N, true);
  EXPECT_EQ(entity.oldest_dl_repeat(), 2);
  entity.on_ack(7, D, true);
  EXPECT_EQ(entity.oldest_dl_repeat(), 7);
  EXPECT_EQ(entity.dl_repeat(), 1U << 7 | 1U << 2 | 1U << 9);
}

TEST_F(HarqEntityTest, AwaitsPusch) {
  start_ul(4);
  EXPECT_TRUE(entity.awaits_pusch(ul_slot()));
  EXPECT_FALSE(entity.awaits_pusch(ul_slot() + 1));
  EXPECT_EQ(entity.last_ul_slot(), ul_slot());
  EXPECT_EQ(entity.last_grant_slot(), dl_slot());
  entity.on_pusch(4, kFailed);
  EXPECT_FALSE(entity.awaits_pusch(ul_slot()));
}

// phy.md 6.1: the process has one right and L1 another one; repetitions copy nothing.
TEST_F(HarqEntityTest, BlockLivesUntilTheEnd) {
  AlignedVector<std::byte> memory(BufferPool::required_bytes(128, 2));
  const auto pool = std::move(BufferPool::create("tb", 128, 2, memory).value());
  pool->bind_owner();
  start_dl();
  {
    BufferPtr block = pool->try_acquire();
    block.set_window(0, 100);
    block.bytes()[0] = 42;
    const rt::RtScope scope;
    entity.set_dl_block(0, std::move(block));
  }
  BufferPtr first = BufferPtr::adopt(entity.share_dl_block(0));
  EXPECT_EQ(first.bytes().size(), 100U);
  entity.on_ack(0, N, true);
  repeat_dl();
  const BufferPtr second = BufferPtr::adopt(entity.share_dl_block(0));
  EXPECT_EQ(second.bytes().data(), first.bytes().data());
  entity.on_ack(0, AckState::Ack, true);
  EXPECT_EQ(first.bytes()[0], 42);  // L1 is still at it
  EXPECT_TRUE(pool->try_acquire());
}

using HarqEntityDeathTest = HarqEntityTest;
TEST_F(HarqEntityDeathTest, Misuse) {
  start_dl();
  EXPECT_DEATH(entity.start_dl(0, dl_slot(), tb_of(1)), "not free");
  EXPECT_DEATH(entity.repeat_dl(0, dl_slot()), "nothing to repeat");
  EXPECT_DEATH(entity.open(kRnti, 16, 16, 4), "open");
  start_dl(9);
  EXPECT_DEATH(entity.set_processes(8, 16), "in use");
  start_ul();
  EXPECT_DEATH(entity.start_ul(1, dl_slot() + 1, ul_slot(), tb_of(1)), "out of order");
}

// --- HarqRelease -------------------------------------------------------------------------------

TEST(HarqReleaseQueue, OneEntryForEachRnti) {
  HarqReleaseQueue queue;
  queue.add(1, 0b1);
  queue.add(2, 0b10);
  queue.add(1, 0b100);
  EXPECT_EQ(queue.size(), 2U);
  phy::UlTtiRequest request{};
  {
    const rt::RtScope scope;
    queue.fill(request);
  }
  ASSERT_EQ(request.harq_release.size(), 2U);
  EXPECT_EQ(request.harq_release[0].rnti, 1);
  EXPECT_EQ(request.harq_release[0].harq_mask, 0b101);
  EXPECT_EQ(queue.size(), 0U);
}

// 2.3: 32 in a slot, the others in a later one, but never after a new TB of the same process.
TEST(HarqReleaseQueue, OverflowGoesToTheNextRequest) {
  HarqReleaseQueue queue;
  for (Rnti rnti = 100; rnti < 140; ++rnti) queue.add(rnti, 1);
  phy::UlTtiRequest request{};
  phy::PuschPdu pusch{};
  pusch.rnti = 139;
  request.pusch.push_back(pusch);
  queue.fill(request);
  ASSERT_EQ(request.harq_release.size(), 32U);
  EXPECT_EQ(request.harq_release[0].rnti, 139);
  EXPECT_EQ(request.harq_release[1].rnti, 100);
  EXPECT_EQ(request.harq_release[31].rnti, 130);
  EXPECT_TRUE(queue.is_pending(131));
  EXPECT_FALSE(queue.is_pending(139));
  phy::UlTtiRequest next{};
  queue.fill(next);
  EXPECT_EQ(next.harq_release.size(), 8U);
  EXPECT_FALSE(queue.is_pending(131));
}

}  // namespace
}  // namespace gstack::ran
