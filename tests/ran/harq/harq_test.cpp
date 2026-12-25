#include "ran/mac/harq/harq.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <random>
#include <vector>

#include "tests/common/rt_guard/require.h"

namespace gstack::ran {
namespace {

using phy::DetState;

constexpr UeIndex kUe{3};
constexpr Rnti kRnti = 0x4700;
constexpr SlotPoint kDlSlot{0, 7, 3}, kUlSlot{0, 7, 8};

HarqTb tb_of(uint32_t bytes) {
  HarqTb tb{};
  tb.size_bytes = bytes;
  return tb;
}

class HarqTest : public testing::Test {
 protected:
  HarqTest() { entity().open(kRnti, 16, 16, 4); }
  HarqEntity& entity() { return harq->ue(kUe); }

  uint32_t expect_pusch(uint8_t harq_id, uint16_t harq_bits = 0,
                        const std::vector<AckBit>& acks = {}) {
    UlExpectation expectation{};
    expectation.entity = &entity();
    expectation.slot = kUlSlot;
    expectation.pusch = true;
    expectation.harq_id = harq_id;
    expectation.harq_bits = harq_bits;
    for (const AckBit& ack : acks) expectation.acks.push_back(ack);
    const rt::RtScope scope;
    return harq->expect(expectation).value();
  }
  uint32_t expect_pucch(uint16_t harq_bits, bool sr, bool csi,
                        const std::vector<AckBit>& acks = {}) {
    UlExpectation expectation{};
    expectation.entity = &entity();
    expectation.slot = kUlSlot;
    expectation.sr = sr;
    expectation.csi = csi;
    expectation.harq_bits = harq_bits;
    for (const AckBit& ack : acks) expectation.acks.push_back(ack);
    const rt::RtScope scope;
    return harq->expect(expectation).value();
  }
  AckBit sent(uint8_t harq_id, uint8_t bit) {
    entity().start_dl(harq_id, kDlSlot, tb_of(100));
    return {harq_id, bit, entity().dl_seq(harq_id)};
  }

  CrcResult crc(uint32_t handle, DetState state, bool ok, bool deadline_hit = false) {
    phy::CrcEntry entry{};
    entry.handle = handle;
    entry.rnti = kRnti;
    entry.pusch.state = state;
    entry.tb_ok = ok;
    entry.deadline_hit = deadline_hit;
    const rt::RtScope scope;
    return harq->on_crc(entry);
  }
  // bits: HARQ-ACK, SR, CSI one after the other, the first one at the left
  UciResult uci(uint32_t handle, DetState state, uint16_t n_harq, uint16_t n_sr, uint16_t n_csi,
                uint16_t bits = 0, phy::CrcStatus status = phy::CrcStatus::NotPresent) {
    phy::UciEntry entry{};
    entry.handle = handle;
    entry.rnti = kRnti;
    entry.harq = {0, n_harq, status, {state, 0}};
    entry.sr = {n_harq, n_sr, status, {state, 0}};
    entry.csi1 = {static_cast<uint16_t>(n_harq + n_sr), n_csi, status, {state, 0}};
    entry.payload[0] = static_cast<uint8_t>(bits >> 8);
    entry.payload[1] = static_cast<uint8_t>(bits);
    const rt::RtScope scope;
    return harq->on_uci(entry);
  }
  void error(phy::MessageId message, phy::ErrorCode code, SlotPoint slot,
             phy::PduType type = phy::PduType::None, uint32_t pdu = 0) {
    phy::ErrorIndication indication{};
    indication.message = message;
    indication.code = code;
    indication.pdu_type = type;
    indication.pdu = pdu;
    const rt::RtScope scope;
    harq->on_error(indication, slot);
  }

  std::unique_ptr<Harq> harq = std::make_unique<Harq>();
};

// --- PUSCH: the second table of 2.3 ------------------------------------------------------------

TEST_F(HarqTest, PuschDtx) {
  entity().start_ul(2, kDlSlot, kUlSlot, tb_of(50));
  const CrcResult result = crc(expect_pusch(2), DetState::Dtx, false);
  EXPECT_EQ(result.entity, &entity());
  EXPECT_EQ(result.harq_id, 2);
  EXPECT_EQ(result.slot, kUlSlot);
  EXPECT_EQ(result.effect.olla, Olla::None);
  EXPECT_EQ(result.effect.contact, Contact::Missed);
  EXPECT_TRUE(result.effect.raise_al);
  EXPECT_EQ(harq->open_records(), 0U);
}

TEST_F(HarqTest, PuschNotProcessed) {
  entity().start_ul(2, kDlSlot, kUlSlot, tb_of(50));
  const CrcResult result = crc(expect_pusch(2), DetState::NotProcessed, false);
  EXPECT_EQ(result.effect.olla, Olla::None);
  EXPECT_EQ(result.effect.contact, Contact::None);
  EXPECT_FALSE(result.effect.raise_al);
}

TEST_F(HarqTest, PuschDeadlineHit) {
  entity().start_ul(2, kDlSlot, kUlSlot, tb_of(50));
  const CrcResult result = crc(expect_pusch(2), DetState::Present, false, true);
  EXPECT_EQ(result.effect.olla, Olla::None);
  EXPECT_EQ(result.effect.contact, Contact::Heard);
  EXPECT_FALSE(result.effect.raise_al);
}

TEST_F(HarqTest, PoolExhaustedComesBeforeTheCrc) {
  entity().start_ul(2, kDlSlot, kUlSlot, tb_of(50));
  const uint32_t handle = expect_pusch(2);
  error(phy::MessageId::UlTti, phy::ErrorCode::PoolExhausted, kUlSlot, phy::PduType::Pusch, handle);
  EXPECT_EQ(crc(handle, DetState::Present, false).effect.olla, Olla::None);

  // The next PUSCH is not concerned.
  entity().repeat_ul(2, kDlSlot + 10, kUlSlot + 10);
  entity().start_ul(4, kDlSlot + 11, kUlSlot + 11, tb_of(50));
  EXPECT_EQ(crc(expect_pusch(4), DetState::Present, false).effect.olla, Olla::Nack);
}

TEST_F(HarqTest, PuschDelivered) {
  entity().start_ul(2, kDlSlot, kUlSlot, tb_of(50));
  const uint32_t handle = expect_pusch(2);
  const CrcResult result = crc(handle, DetState::Present, true);
  EXPECT_TRUE(result.tb_ok);
  EXPECT_EQ(result.effect.olla, Olla::Ack);
  EXPECT_EQ(result.effect.contact, Contact::Heard);
  EXPECT_EQ(harq->open_records(), 1U);  // RxData is still to come
  phy::RxDataEntry data{};
  data.handle = handle;
  EXPECT_EQ(harq->on_rx_data(data).entity, &entity());
  EXPECT_EQ(harq->open_records(), 0U);
  EXPECT_EQ(harq->on_rx_data(data).entity, nullptr);
  EXPECT_EQ(harq->counters().unknown_handle, 1U);
}

// --- A result finds its own TB only ------------------------------------------------------------

TEST_F(HarqTest, ReleasedWhileDecoding) {
  entity().start_ul(2, kDlSlot, kUlSlot, tb_of(50));
  const uint32_t old = expect_pusch(2);
  entity().release_all();
  // The process is free at once and may be used again in the same UlTtiRequest.
  entity().start_ul(2, kDlSlot + 1, kUlSlot + 1, tb_of(60));
  const uint32_t current = expect_pusch(2);
  EXPECT_NE(old, current);
  EXPECT_EQ(crc(old, DetState::NotProcessed, false).entity, nullptr);
  EXPECT_EQ(entity().ul_repeat(), 0);
  EXPECT_EQ(harq->counters().stale, 1U);
  EXPECT_EQ(crc(current, DetState::Present, false).entity, &entity());
  EXPECT_EQ(entity().ul_repeat(), 1U << 2);
  EXPECT_EQ(harq->open_records(), 0U);
}

// The old TB of process 0 is still being decoded when the Msg3 of its UE has come.
TEST_F(HarqTest, OneProcessReleasedWhileDecoding) {
  entity().start_ul(0, kDlSlot, kUlSlot, tb_of(50));
  entity().start_ul(1, kDlSlot + 1, kUlSlot + 1, tb_of(50));
  const uint32_t old = expect_pusch(0);
  const uint32_t other = expect_pusch(1);
  entity().release_ul(0);
  entity().start_ul(0, kDlSlot + 2, kUlSlot + 10, tb_of(60));
  const uint32_t current = expect_pusch(0);
  EXPECT_EQ(crc(old, DetState::Present, false).entity, nullptr);
  EXPECT_EQ(crc(other, DetState::Present, false).effect.olla, Olla::Nack);
  EXPECT_EQ(crc(current, DetState::Present, true).effect.olla, Olla::Ack);
  EXPECT_EQ(harq->counters().stale, 1U);
}

TEST_F(HarqTest, TbOfARemovedUe) {
  entity().start_ul(2, kDlSlot, kUlSlot, tb_of(50));
  const uint32_t handle = expect_pusch(2);
  EXPECT_NE(crc(handle, DetState::Present, true).entity, nullptr);
  entity().close();
  entity().open(kRnti + 1, 16, 16, 4);
  phy::RxDataEntry data{};
  data.handle = handle;
  EXPECT_EQ(harq->on_rx_data(data).entity, nullptr);
  EXPECT_EQ(harq->open_records(), 0U);
}

// The UE lives on, but the process was released before its CRC: nobody may see the TB.
TEST_F(HarqTest, TbOfAReleasedProcess) {
  entity().start_ul(2, kDlSlot, kUlSlot, tb_of(50));
  const uint32_t handle = expect_pusch(2);
  entity().release_ul(2);
  EXPECT_EQ(crc(handle, DetState::Present, true).entity, nullptr);
  phy::RxDataEntry data{};
  data.handle = handle;
  EXPECT_EQ(harq->on_rx_data(data).entity, nullptr);
  EXPECT_EQ(harq->open_records(), 0U);
}

TEST_F(HarqTest, UciOfARemovedUe) {
  const uint32_t handle = expect_pucch(0, true, true);
  entity().close();
  entity().open(kRnti + 1, 16, 16, 4);
  const UciResult result = uci(handle, DetState::Present, 0, 1, 4, 0xFFFF);
  EXPECT_EQ(result.entity, nullptr);
  EXPECT_FALSE(result.cqi.has_value());
}

TEST_F(HarqTest, HandleIsNotReusedAtOnce) {
  std::vector<uint32_t> handles;
  for (int i = 0; i < 3; ++i) {
    handles.push_back(expect_pucch(0, true, false));
    uci(handles.back(), DetState::Dtx, 0, 1, 0);
  }
  EXPECT_NE(handles[0], handles[1]);
  EXPECT_NE(handles[1], handles[2]);
  EXPECT_EQ(uci(handles[0], DetState::Present, 0, 1, 0, 0x8000).entity, nullptr);
  EXPECT_EQ(harq->counters().unknown_handle, 1U);
}

TEST_F(HarqTest, FullTable) {
  std::vector<uint32_t> handles;
  handles.reserve(512);
  for (int i = 0; i < 512; ++i) handles.push_back(expect_pucch(0, true, false));
  EXPECT_EQ(harq->open_records(), 512U);
  UlExpectation expectation{};
  expectation.entity = &entity();
  expectation.slot = kUlSlot;
  expectation.harq_bits = 1;
  expectation.acks.push_back(sent(6, 0));
  EXPECT_FALSE(harq->expect(expectation).has_value());
  EXPECT_EQ(entity().dl_repeat(), 1U << 6);
  entity().start_ul(1, kDlSlot, kUlSlot, tb_of(50));
  expectation = {};
  expectation.entity = &entity();
  expectation.slot = kUlSlot;
  expectation.pusch = true;
  expectation.harq_id = 1;
  EXPECT_FALSE(harq->expect(expectation).has_value());
  EXPECT_EQ(entity().ul_repeat(), 1U << 1);
  EXPECT_EQ(harq->counters().no_record, 2U);
  uci(handles[100], DetState::Dtx, 0, 1, 0);
  EXPECT_EQ(expect_pucch(0, true, false) % 512, handles[100] % 512);
}

// --- UCI ---------------------------------------------------------------------------------------

TEST_F(HarqTest, AckBitsByPosition) {
  const uint32_t handle =
      expect_pucch(4, true, true, {sent(9, 0), sent(1, 1), sent(4, 3)});  // DAI 2 has got lost
  // ACK, NACK, (hole), ACK; positive SR; CQI 11
  const UciResult result = uci(handle, DetState::Present, 4, 1, 4, 0b1001'1101'1000'0000);
  ASSERT_EQ(result.acks.size(), 3U);
  EXPECT_EQ(result.acks[0].harq_id, 9);
  EXPECT_TRUE(result.acks[0].ok);
  EXPECT_EQ(result.acks[0].olla, Olla::Ack);
  EXPECT_EQ(result.acks[1].harq_id, 1);
  EXPECT_FALSE(result.acks[1].ok);
  EXPECT_EQ(result.acks[1].olla, Olla::Nack);
  EXPECT_TRUE(result.acks[2].ok);
  EXPECT_EQ(result.sr, UciResult::Sr::Positive);
  EXPECT_EQ(result.cqi, 0b1011);
  EXPECT_EQ(result.effect.contact, Contact::Heard);
  EXPECT_FALSE(result.effect.raise_al);
  EXPECT_EQ(entity().dl_repeat(), 1U << 1);
}

TEST_F(HarqTest, UciDtx) {
  const UciResult result =
      uci(expect_pucch(2, true, false, {sent(0, 0), sent(1, 1)}), DetState::Dtx, 2, 1, 0);
  ASSERT_EQ(result.acks.size(), 2U);
  EXPECT_FALSE(result.acks[0].ok);
  EXPECT_EQ(result.acks[0].olla, Olla::None);
  EXPECT_EQ(result.effect.contact, Contact::Missed);  // once for the whole PUCCH
  EXPECT_TRUE(result.effect.raise_al);
  EXPECT_EQ(result.sr, UciResult::Sr::Unknown);
  EXPECT_EQ(entity().dl_repeat(), 0b11);
}

// phy.md 6.3: a CRC error counts as Dtx.
TEST_F(HarqTest, UciCrcError) {
  const UciResult result = uci(expect_pucch(1, false, true, {sent(0, 0)}), DetState::Present, 1, 0,
                               4, 0xFFFF, phy::CrcStatus::Fail);
  EXPECT_FALSE(result.acks[0].ok);
  EXPECT_FALSE(result.cqi.has_value());
  EXPECT_EQ(result.effect.contact, Contact::Missed);
}

TEST_F(HarqTest, UciNotProcessed) {
  const UciResult result =
      uci(expect_pucch(1, true, true, {sent(0, 0)}), DetState::NotProcessed, 1, 1, 4);
  EXPECT_EQ(result.acks[0].olla, Olla::None);
  EXPECT_EQ(result.effect.contact, Contact::None);
  EXPECT_FALSE(result.effect.raise_al);
  EXPECT_EQ(result.sr, UciResult::Sr::Unknown);
  EXPECT_FALSE(result.cqi.has_value());
  EXPECT_EQ(entity().dl_repeat(), 1);
}

// 2.12: SR alone is no event, and Dtx is a negative one.
TEST_F(HarqTest, SrAlone) {
  UciResult result = uci(expect_pucch(0, true, false), DetState::Dtx, 0, 1, 0);
  EXPECT_EQ(result.sr, UciResult::Sr::Negative);
  EXPECT_EQ(result.effect.contact, Contact::None);
  result = uci(expect_pucch(0, true, false), DetState::Present, 0, 1, 0, 0x8000);
  EXPECT_EQ(result.sr, UciResult::Sr::Positive);
  EXPECT_EQ(result.effect.contact, Contact::None);
  result = uci(expect_pucch(0, true, false), DetState::NotProcessed, 0, 1, 0);
  EXPECT_EQ(result.sr, UciResult::Sr::Unknown);
}

TEST_F(HarqTest, CsiAloneIsAnEvent) {
  UciResult result = uci(expect_pucch(0, false, true), DetState::Dtx, 0, 0, 4);
  EXPECT_EQ(result.effect.contact, Contact::Missed);
  EXPECT_FALSE(result.effect.raise_al);  // no DCI was missed
  EXPECT_EQ(result.sr, UciResult::Sr::NotExpected);
  result = uci(expect_pucch(0, false, true), DetState::Present, 0, 0, 4, 0xF000);
  EXPECT_EQ(result.effect.contact, Contact::Heard);
  EXPECT_EQ(result.cqi, 15);
}

// Whatever the bits are: a UE without the SR sends the CSI one bit earlier.
TEST_F(HarqTest, CqiBehindAnSrInDoubt) {
  for (const bool in_doubt : {false, true}) {
    UlExpectation expectation{};
    expectation.entity = &entity();
    expectation.slot = kUlSlot;
    expectation.sr = expectation.csi = true;
    expectation.sr_in_doubt = in_doubt;
    const auto handle = harq->expect(expectation);
    ASSERT_TRUE(handle.has_value());
    const UciResult result = uci(*handle, DetState::Present, 0, 1, 4, 0b0111'1000'0000'0000);
    EXPECT_EQ(result.cqi, 15);
    EXPECT_EQ(result.cqi_in_doubt, in_doubt);
  }
}

// --- Slots that were not on the air ------------------------------------------------------------

TEST_F(HarqTest, LostSlotExplainsDtx) {
  for (const phy::ErrorCode code : {phy::ErrorCode::LateRequest, phy::ErrorCode::SlotMissed}) {
    const AckBit first = sent(0, 0);
    entity().start_dl(1, kDlSlot + 1, tb_of(100));
    const uint32_t handle = expect_pucch(2, false, false, {first, {1, 1, entity().dl_seq(1)}});
    error(phy::MessageId::DlTti, code, kDlSlot + 1);
    EXPECT_EQ(entity().dl_repeat(), 0b10);  // at once
    const UciResult result = uci(handle, DetState::Dtx, 2, 0, 0);
    ASSERT_EQ(result.acks.size(), 1U);
    EXPECT_EQ(result.acks[0].harq_id, 0);
    EXPECT_EQ(result.effect.contact, Contact::None);
    EXPECT_FALSE(result.effect.raise_al);
    entity().release_all();
  }
}

TEST_F(HarqTest, LostGrantExplainsDtxOfPuschAndItsUci) {
  for (const bool crc_first : {true, false}) {
    entity().start_ul(2, kDlSlot, kUlSlot, tb_of(50));
    entity().start_dl(0, kDlSlot + -1, tb_of(100));
    const uint32_t handle = expect_pusch(2, 1, {{0, 0, entity().dl_seq(0)}});
    error(phy::MessageId::DlTti, phy::ErrorCode::SlotMissed, kDlSlot);
    CrcResult crc_result{};
    if (crc_first) crc_result = crc(handle, DetState::Dtx, false);
    const UciResult uci_result = uci(handle, DetState::Dtx, 1, 0, 0);
    if (!crc_first) crc_result = crc(handle, DetState::Dtx, false);
    EXPECT_TRUE(crc_result.grant_lost);
    EXPECT_EQ(crc_result.effect.contact, Contact::None);
    EXPECT_FALSE(crc_result.effect.raise_al);
    EXPECT_EQ(uci_result.effect.contact, Contact::None);
    EXPECT_FALSE(uci_result.effect.raise_al);
    EXPECT_EQ(entity().dl_repeat(), 1);
    EXPECT_EQ(entity().ul_repeat(), 1U << 2);
    EXPECT_EQ(harq->open_records(), 0U);
    entity().reset(kRnti);
  }
}

TEST_F(HarqTest, OtherErrorsChangeNothing) {
  sent(0, 0);
  error(phy::MessageId::UlTti, phy::ErrorCode::LateRequest, kDlSlot);
  error(phy::MessageId::DlTti, phy::ErrorCode::InvalidPdu, kDlSlot, phy::PduType::Pdsch);
  EXPECT_EQ(entity().dl_repeat(), 0);
  EXPECT_EQ(harq->counters().unknown_handle, 0U);
}

TEST_F(HarqTest, Stop) {
  entity().start_ul(2, kDlSlot, kUlSlot, tb_of(50));
  sent(0, 0);
  const uint32_t handle = expect_pusch(2);
  crc(handle, DetState::NotProcessed, false);
  {
    const rt::RtScope scope;
    harq->on_stopped();
  }
  EXPECT_EQ(entity().ul_free(), 0xFFFF);
  EXPECT_EQ(entity().dl_free(), 0xFFFF);
  EXPECT_EQ(harq->releases().size(), 0U);
  EXPECT_EQ(entity().rnti(), kRnti);
}

TEST_F(HarqTest, Counters) {
  entity().start_ul(0, kDlSlot, kUlSlot, tb_of(50));
  for (int i = 0; i < 4; ++i) {
    EXPECT_EQ(crc(expect_pusch(0), DetState::NotProcessed, false).given_up, i == 3);
    if (i < 3) entity().repeat_ul(0, kDlSlot + 10 * (i + 1), kUlSlot + 10 * (i + 1));
  }
  EXPECT_EQ(harq->counters().ul_given_up, 1U);
  EXPECT_EQ(harq->counters().not_processed, 1U);
}

// --- Random order: 13.1, "handle eslemesi" -----------------------------------------------------

// Many transmissions are on the way at a time, their results come in any order, and processes are
// released in between. The truth is kept outside of the class under test.
TEST_F(HarqTest, RandomResults) {
  struct Pending {
    uint32_t handle;
    uint8_t harq_id;
    uint64_t tb;
    bool data;
  };
  std::mt19937 random(7);
  std::vector<Pending> pending;
  std::vector<uint64_t> tb_of_process(16, 0);  // 0: free
  uint64_t last_tb = 0;
  int64_t slot = 100;
  uint64_t applied = 0;
  uint64_t dropped = 0;
  for (int step = 0; step < 200000; ++step) {
    const auto action = static_cast<uint32_t>(random() % 10);
    if (action < 5) {
      const auto id = static_cast<uint8_t>(random() % 16);
      ++slot;
      if (tb_of_process[id] == 0) {
        entity().start_ul(id, slot_point(slot), slot_point(slot + 5), tb_of(10));
        tb_of_process[id] = ++last_tb;
      } else if ((uint32_t{entity().ul_repeat()} >> id & 1U) != 0) {
        entity().repeat_ul(id, slot_point(slot), slot_point(slot + 5));
      } else {
        continue;
      }
      pending.push_back({expect_pusch(id), id, tb_of_process[id], false});
    } else if (action < 9 && !pending.empty()) {
      const size_t place = random() % pending.size();
      const Pending item = pending[place];
      const bool current = tb_of_process[item.harq_id] == item.tb;
      if (item.data) {
        phy::RxDataEntry data{};
        data.handle = item.handle;
        harq->on_rx_data(data);
        pending.erase(pending.begin() + static_cast<std::ptrdiff_t>(place));
        continue;
      }
      const auto kind = static_cast<uint32_t>(random() % 4);
      const CrcResult result = crc(item.handle,
                                   kind == 0   ? DetState::Dtx
                                   : kind == 1 ? DetState::NotProcessed
                                               : DetState::Present,
                                   kind == 3);
      ASSERT_EQ(result.entity != nullptr, current) << step;
      ++(current ? applied : dropped);
      if (current) {
        ASSERT_EQ(result.harq_id, item.harq_id);
        if (result.tb_ok || result.given_up) tb_of_process[item.harq_id] = 0;
      }
      if (kind == 3) {
        pending[place].data = true;
      } else {
        pending.erase(pending.begin() + static_cast<std::ptrdiff_t>(place));
      }
    } else if (action == 9 && random() % 20 == 0) {
      entity().release_all();
      tb_of_process.assign(16, 0);
    }
    ASSERT_EQ(harq->open_records(), pending.size());
  }
  EXPECT_GT(applied, 10000U);
  EXPECT_GT(dropped, 1000U);
  EXPECT_EQ(harq->counters().unknown_handle, 0U);
}

TEST(PuschDue, FromTheTable) {
  SlotTiming timing{};
  timing.period_slots = 10;
  timing.ul[8].pusch_due_lead = 5;
  timing.ul[9].pusch_due_lead = 6;
  EXPECT_EQ(pusch_due(timing, {0, 1023, 18}), (SlotPoint{1, 0, 3}));
  EXPECT_EQ(pusch_due(timing, {0, 4, 9}), (SlotPoint{0, 4, 15}));
}

}  // namespace
}  // namespace gstack::ran
