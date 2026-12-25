#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <set>
#include <vector>

#include "common/rt/guard.h"
#include "common/types.h"
#include "ran/mac/sched/pucch/pucch_allocator.h"
#include "tests/ran/grid/re_auditor.h"
#include "tests/ran/grid/test_cell.h"

namespace gstack::ran {
namespace {

using test::make_test_cell;
using test::make_test_ue;

constexpr int64_t kFrame = 40;  // slot 0 of the grid is slot 0 of the TDD pattern, frame 2

// --- Codebook ----------------------------------------------------------------------------------

// TS 38.213 V17.14.0 9.1.3.1 as a UE may do it: every DCI has the next higher number whose
// remainder is its DAI.
TEST(Type2Codebook, AllLossesUpToEight) {
  for (uint32_t n = 0; n <= 8; ++n) {
    for (uint32_t received = 0; received < 1U << n; ++received) {
      for (const bool with_ul_dai : {false, true}) {
        const auto ul_dai = static_cast<uint8_t>(n == 0 ? 3 : (n - 1) % 4);
        std::vector<uint32_t> places;
        uint32_t next = 0;
        for (uint32_t i = 0; i < n; ++i) {
          if ((received >> i & 1U) == 0) continue;
          while (next % 4 != i % 4) ++next;
          places.push_back(next++);
        }
        if (with_ul_dai && !(received == 0 && ul_dai == 3)) {
          while (next == 0 || (next - 1) % 4 != ul_dai) ++next;
        }
        const rt::RtScope scope;
        const AckCodebook codebook =
            type2_codebook(static_cast<uint8_t>(n), static_cast<uint8_t>(received),
                           with_ul_dai ? ul_dai : kNoUlDai);
        ASSERT_EQ(codebook.n_bits, next) << n << " " << received << " " << with_ul_dai;
        size_t k = 0;
        for (uint32_t i = 0; i < n; ++i) {
          if ((received >> i & 1U) != 0) {
            ASSERT_EQ(codebook.bit[i], places[k++]);
          }
        }
      }
    }
  }
}

// --- The allocator -----------------------------------------------------------------------------

class PucchTest : public testing::TestWithParam<uint16_t> {
 protected:
  PucchTest() {
    for (uint8_t u = 0; u < 32; ++u) configs.push_back(make_test_ue(cell, u));
    pucch.advance(slot(0));
  }
  static SlotPoint slot(int n) { return slot_point(kFrame + n); }

  void add_ue(uint16_t ue, bool periodic = false) {
    harq->ue(UeIndex{ue}).open(static_cast<Rnti>(1000 + ue), 16, 16, 4);
    pucch.set_ue(UeIndex{ue}, configs[ue], nullptr);
    if (!periodic) pucch.release_periodic(UeIndex{ue});
  }
  HarqEntity& entity(uint16_t ue) { return harq->ue(UeIndex{ue}); }

  // A PDSCH in the DL slot; false: refused
  bool send(uint16_t ue, int dl_slot) {
    const rt::RtScope scope;
    const auto place = pucch.find_ack(UeIndex{ue}, slot(dl_slot));
    if (!place) return false;
    const auto harq_id = static_cast<uint8_t>(std::countr_zero(entity(ue).dl_free()));
    entity(ue).start_dl(harq_id, slot(dl_slot), HarqTb{});
    pucch.add_ack(UeIndex{ue}, *place, harq_id);
    last = *place;
    return true;
  }
  phy::UlTtiRequest build(int ul_slot) {
    phy::UlTtiRequest request{};
    {
      const rt::RtScope scope;
      pucch.build(slot(ul_slot), request);
    }
    auditor.check(request);
    EXPECT_EQ(auditor.count(), 0U) << (auditor.findings().empty() ? "" : auditor.findings()[0]);
    return request;
  }
  void grant(uint16_t ue, int dl_slot, int ul_slot, RbRange rb, bool has_dai) {
    const HarqTx tx = entity(ue).start_ul(0, slot(dl_slot), slot(ul_slot), HarqTb{});
    PuschGrant pusch{};
    pusch.rank = PuschGrant::Rank::NewData;
    pusch.entity = &entity(ue);
    pusch.granted_in = slot(dl_slot);
    pusch.has_dai = has_dai;
    pusch.n_cb = 1;
    pusch.pdu.rnti = entity(ue).rnti();
    pusch.pdu.harq_id = tx.harq_id;
    pusch.pdu.freq = {phy::kFreqAllocRange, rb.start, rb.n_rb, {}};
    pusch.pdu.n_symbols = 14;
    grid.add_pusch(slot(ul_slot), pusch);
  }

  uint16_t n() const { return GetParam(); }
  CellConfig cell = make_test_cell({.n_rb = GetParam()});
  CellLayout layout = make_cell_layout(cell).value();
  UlGrid grid{layout, 14};
  std::unique_ptr<Harq> harq = std::make_unique<Harq>();
  std::unique_ptr<PucchAllocator> allocator = std::make_unique<PucchAllocator>(layout, grid, *harq);
  PucchAllocator& pucch = *allocator;
  std::vector<UeL2Config> configs;
  test::ReAuditor auditor{cell};
  AckPlace last{};
};
INSTANTIATE_TEST_SUITE_P(Bandwidth, PucchTest, testing::Values(51, 106));

// The K1 of 2.2 for every DL slot, and the DAI that counts them
TEST_P(PucchTest, K1AndDai) {
  add_ue(0);
  const std::array<int, 8> ul_slot = {8, 8, 8, 8, 9, 9, 9, 9};
  const std::array<int, 8> k1 = {8, 7, 6, 5, 5, 4, 3, 2};
  for (int dl = 0; dl < 8; ++dl) {
    ASSERT_TRUE(send(0, dl)) << dl;
    EXPECT_EQ(last.ul_slot, slot(ul_slot[static_cast<size_t>(dl)]));
    EXPECT_EQ(last.harq_timing, k1[static_cast<size_t>(dl)] - 1);
    EXPECT_EQ(last.dai, dl % 4);
    EXPECT_FALSE(send(0, dl)) << "a second PDSCH in the slot";
  }
  EXPECT_FALSE(send(0, 8));  // a UL slot
  EXPECT_FALSE(send(0, 9));
}

// The table of 2.13: PRBs of both hops, start symbol and format, for all UEs and resources
TEST_P(PucchTest, ResourceTable) {
  for (uint16_t ue = 0; ue < 32; ++ue) {
    allocator = std::make_unique<PucchAllocator>(layout, grid, *harq);
    PucchAllocator& fresh = *allocator;
    fresh.advance(slot(0) + -50);
    fresh.advance(slot(0));
    entity(ue).open(static_cast<Rnti>(1000 + ue), 16, 16, 4);
    fresh.set_ue(UeIndex{ue}, configs[ue], nullptr);
    fresh.release_periodic(UeIndex{ue});
    const auto place = fresh.find_ack(UeIndex{ue}, slot(0));
    ASSERT_TRUE(place.has_value());
    entity(ue).start_dl(0, slot(0), HarqTb{});
    fresh.add_ack(UeIndex{ue}, *place, 0);
    phy::UlTtiRequest request{};
    fresh.build(slot(8), request);
    ASSERT_EQ(request.pucch.size(), 1U);
    const phy::PucchPdu& pdu = request.pucch[0];  // resource 1, position B
    EXPECT_EQ(pdu.format, 0);
    EXPECT_EQ(pdu.start_prb, n() - 1);
    EXPECT_EQ(pdu.second_hop_prb, 0);
    EXPECT_EQ(pdu.start_symbol, 2 * (ue % 6));
    EXPECT_EQ(pdu.n_symbols, 2);
    EXPECT_TRUE(pdu.freq_hopping);
    EXPECT_EQ(pdu.n_rb, 1);
    EXPECT_EQ(pdu.harq_bits, 1);
    EXPECT_EQ(pdu.sr_bits, 0);
    EXPECT_EQ(pdu.rnti, 1000 + ue);
    EXPECT_EQ(pdu.hopping_id, cell.phy.phys_cell_id);
    EXPECT_EQ(pdu.group_hopping, phy::kGroupHoppingNeither);
    EXPECT_EQ(pdu.bwp_size, n());
    entity(ue).close();
  }
}

// 2.13: "SR: Periyot 10, ofset 8 + (q mod 2)", CSI by the table of offsets; format 2 with M RBs
TEST_P(PucchTest, PeriodicOccasionsOf32Ues) {
  for (uint16_t ue = 0; ue < 32; ++ue) add_ue(ue, true);
  constexpr std::array<int, 8> kCsiOffset = {8, 9, 18, 19, 28, 29, 38, 39};
  for (int n_slot = 0; n_slot < 80; ++n_slot) {
    if (n_slot != 0) pucch.advance(slot(n_slot));
    if (n_slot % 10 < 7) continue;
    const phy::UlTtiRequest request = build(n_slot);
    std::set<uint16_t> with_sr;
    std::set<uint16_t> with_csi;
    for (const phy::PucchPdu& pdu : request.pucch) {
      if (pdu.sr_bits != 0) with_sr.insert(pdu.rnti);
      if (pdu.csi1_bits != 0) {
        with_csi.insert(pdu.rnti);
        EXPECT_EQ(pdu.format, 2);
        EXPECT_EQ(pdu.n_rb, 2);
        EXPECT_EQ(pdu.start_prb, 2);
        EXPECT_EQ(pdu.second_hop_prb, n() - 4);
        EXPECT_EQ(pdu.data_scrambling_id, cell.phy.phys_cell_id + 100);
        EXPECT_EQ(pdu.dmrs_scrambling_id, cell.phy.phys_cell_id + 100);
      }
    }
    for (uint16_t ue = 0; ue < 32; ++ue) {
      const int q = ue / 6;
      const auto rnti = static_cast<uint16_t>(1000 + ue);
      EXPECT_EQ(with_sr.count(rnti) != 0, n_slot % 10 == 8 + q % 2) << ue << " " << n_slot;
      EXPECT_EQ(with_csi.count(rnti) != 0, n_slot % 40 == kCsiOffset[static_cast<size_t>(q)]);
    }
  }
}

// 2.13: per slot at most 18 UEs with one bit, 6 with more
TEST_P(PucchTest, CapacityWithOneBit) {
  int served = 0;
  for (uint16_t ue = 0; ue < 32; ++ue) {
    add_ue(ue);
    served += send(ue, 3) ? 1 : 0;
  }
  EXPECT_EQ(served, 18);
  EXPECT_EQ(build(8).pucch.size(), 18U);
}

TEST_P(PucchTest, CapacityWithThreeBits) {
  std::vector<uint16_t> served;
  for (uint16_t ue = 0; ue < 32; ++ue) {
    add_ue(ue);
    if (send(ue, 0) && send(ue, 1) && send(ue, 2)) served.push_back(ue);
  }
  // Each needs two of the three places on format 0 in its group before it comes to format 2.
  EXPECT_EQ(served.size(), 6U);
  size_t n_format2 = 0;
  for (const phy::PucchPdu& pdu : build(8).pucch) n_format2 += pdu.format == 2 ? 1U : 0U;
  EXPECT_EQ(n_format2, 6U);
}

// The table of 2.13 for the RBs of format 2
TEST_P(PucchTest, Format2Rbs) {
  struct Case {
    uint16_t ue;
    int n_acks;
    int ul_slot;
    bool sr, csi;
    uint16_t n_rb;
  };
  // UE 0: SR in slots 8, 18, ..., CSI in slot 8 of 40
  for (const Case& test : {Case{0, 3, 18, true, false, 1}, Case{0, 4, 18, true, false, 1},
                           Case{0, 1, 8, true, true, 1}, Case{0, 3, 8, true, true, 1},
                           Case{0, 4, 8, true, true, 2}, Case{0, 0, 8, true, true, 2}}) {
    allocator = std::make_unique<PucchAllocator>(layout, grid, *harq);
    PucchAllocator& fresh = *allocator;
    fresh.advance(slot(-60));
    fresh.advance(slot(0));
    entity(0).open(1000, 16, 16, 4);
    fresh.set_ue(UeIndex{0}, configs[0], nullptr);
    for (int i = 0; i < test.n_acks; ++i) {
      const SlotPoint dl = slot(test.ul_slot - 8 + i);
      const auto place = fresh.find_ack(UeIndex{0}, dl);
      ASSERT_TRUE(place.has_value());
      entity(0).start_dl(static_cast<uint8_t>(i), dl, HarqTb{});
      fresh.add_ack(UeIndex{0}, *place, static_cast<uint8_t>(i));
    }
    phy::UlTtiRequest request{};
    fresh.build(slot(test.ul_slot), request);
    ASSERT_EQ(request.pucch.size(), 1U);
    const phy::PucchPdu& pdu = request.pucch[0];
    EXPECT_EQ(pdu.format, 2);
    EXPECT_EQ(pdu.harq_bits, test.n_acks);
    EXPECT_EQ(pdu.sr_bits, test.sr ? 1 : 0);
    EXPECT_EQ(pdu.csi1_bits, test.csi ? 4 : 0);
    EXPECT_EQ(pdu.n_rb, test.n_rb) << test.n_acks;
    entity(0).close();
  }
}

// If the UE misses the last DCI, it answers to the ones before. On format 0 its ACK would read as
// two ACKs, so the second DCI moves the answer to another resource.
TEST_P(PucchTest, MissedDciCannotReadAsAck) {
  add_ue(0);
  ASSERT_TRUE(send(0, 0));
  const AckPlace first = last;
  ASSERT_TRUE(send(0, 1));
  const AckPlace second = last;
  EXPECT_NE(first.shape, second.shape);
  // Three and four bits on format 2 without SR: the missing one reads as NACK.
  ASSERT_TRUE(send(0, 2));
  const AckPlace third = last;
  ASSERT_TRUE(send(0, 3));
  EXPECT_EQ(third.shape, last.shape);
  EXPECT_EQ(third.pucch_resource, last.pucch_resource);
}

TEST_P(PucchTest, MissedDciWithSrOrCsi) {
  add_ue(0, true);
  // Slot 18 has SR: the fourth bit would read what is the SR of the UE.
  for (int dl = 10; dl < 13; ++dl) ASSERT_TRUE(send(0, dl));
  const AckPlace third = last;
  ASSERT_TRUE(send(0, 13));
  EXPECT_NE(third.shape, last.shape);
  // Slot 8 has CSI on E: a UE that misses the only DCI sends it there. The next two DCIs can stay
  // on F, since the end of the CSI tells. The fourth needs one RB more than they do.
  for (int dl = 0; dl < 3; ++dl) {
    ASSERT_TRUE(send(0, dl));
    EXPECT_EQ(last.shape.first_hop_rb, n() - 4) << dl;  // F
  }
  ASSERT_TRUE(send(0, 3));
  EXPECT_EQ(last.shape.first_hop_rb, 2);  // E
}

// With no other place free the UE gets no PDSCH: its ACK would read as two.
TEST_P(PucchTest, NoPdschIfTheAnswerWouldBeAmbiguous) {
  for (const uint16_t ue : {uint16_t{0}, uint16_t{6}, uint16_t{12}}) {  // one group, B, C and D
    add_ue(ue);
    ASSERT_TRUE(send(ue, 0));
  }
  EXPECT_FALSE(send(12, 1));
  EXPECT_FALSE(send(12, 2));
  add_ue(18);
  EXPECT_FALSE(send(18, 1));
  // If the slot of the first DCI was not on the air, the UE cannot answer to it.
  entity(12).on_dl_lost(slot(0));
  EXPECT_TRUE(send(12, 2));
  EXPECT_EQ(last.dai, 1);
}

// Every subset of the DCIs that a UE can miss, with SR, with CSI and with neither, and with other
// UEs on the resources: it sends by TS 38.213 V17.14.0 9.1.3.1 and 9.2, L1 reads that as the bits
// the gNB has asked for, and no process may get an ACK without its DCI. If nothing was missed,
// every ACK counts, unless the CSI makes it doubtful.
TEST_P(PucchTest, AnyMissedDcis) {
  for (const uint16_t ue : {uint16_t{0}, uint16_t{6}, uint16_t{12}}) add_ue(ue, ue == 0);
  std::set<uint32_t> n_seen;
  uint32_t n_doubted = 0;
  uint32_t n_read_short = 0;
  uint32_t n_wrong_cqis = 0;
  int start = 0;
  const auto run = [&](int ul_slot, uint32_t n_busy, uint32_t received, bool sr, uint32_t cqi) {
    for (int i = 1; i <= 40; ++i) pucch.advance(slot(start + i));
    start += 40;
    const int first = ul_slot % 10 == 8 ? ul_slot - 8 : ul_slot - 5;
    for (uint32_t i = 0; i < n_busy; ++i) {
      ASSERT_TRUE(send(static_cast<uint16_t>(6 + 6 * i), start + first));
    }
    std::vector<AckPlace> places;
    for (int dl = first; dl < first + 4; ++dl) {
      if (send(0, start + dl)) places.push_back(last);
    }
    const auto n = static_cast<uint32_t>(places.size());
    n_seen.insert(n);
    received &= (1U << n) - 1;
    const phy::UlTtiRequest request = build(start + ul_slot);
    const auto pdu = std::find_if(request.pucch.begin(), request.pucch.end(),
                                  [&](const phy::PucchPdu& p) { return p.rnti == 1000; });
    ASSERT_NE(pdu, request.pucch.end());
    ASSERT_EQ(pdu->harq_bits, n);
    for (const phy::PucchPdu& other : request.pucch) {
      phy::UciEntry silence{};
      silence.handle = other.handle;
      silence.harq.detection.state = phy::DetState::Dtx;
      if (other.rnti != 1000) harq->on_uci(silence);
    }
    const bool has_sr = pdu->sr_bits != 0;
    const bool has_csi = pdu->csi1_bits != 0;

    // The UE: bits in the order of the DCIs, 0 for the ones it knows it has missed
    std::vector<bool> bits;
    for (uint32_t i = 0; i < n; ++i) {
      if ((received >> i & 1U) == 0) continue;
      bits.resize(i, false);
      bits.push_back(true);
    }
    const auto n_acks = static_cast<uint32_t>(bits.size());
    const bool format2 = n_acks > 2 || has_csi;
    const PucchResource& csi = configs[0].pucch.resources[4];
    const uint32_t n_bits = n_acks + (has_sr ? 1U : 0U) + (has_csi ? 4U : 0U);
    const bool only_sr = n_acks == 0 && !has_csi;
    const uint16_t prb = n_acks != 0 ? places[n_acks - 1].shape.first_hop_rb
                         : has_csi   ? csi.start_rb
                                     : configs[0].pucch.resources[0].start_rb;
    const uint16_t symbol = 0;  // of the whole group
    ASSERT_EQ(pdu->start_symbol, symbol);
    phy::UciEntry uci{};
    uci.handle = pdu->handle;
    uci.harq.detection.state = phy::DetState::Dtx;
    if (!only_sr && pdu->start_prb == prb) {  // the SR has a cyclic shift that nobody else has
      ASSERT_EQ(pdu->format, format2 ? 2 : 0);
      if (!format2) {
        ASSERT_EQ(n_acks, n) << "one ACK reads as two";
      } else {
        ASSERT_EQ(pdu->n_rb, n_acks == 0 || n_bits > 8 ? 2 : 1) << "another rate matching";
      }
      if (has_sr) bits.push_back(sr);
      for (uint32_t i = 0; i < 4 && has_csi; ++i) bits.push_back((cqi >> (3 - i) & 1U) != 0);
      n_read_short += n_acks < n ? 1U : 0U;
      bits.resize(size_t{n} + pdu->sr_bits + pdu->csi1_bits, false);  // a linear code
      for (size_t i = 0; i < bits.size(); ++i) {
        if (bits[i]) uci.payload[i / 8] |= static_cast<uint8_t>(0x80U >> i % 8);
      }
      const phy::Detection present{phy::DetState::Present, 0};
      const auto no_crc = phy::CrcStatus::NotPresent;
      const auto at_csi = static_cast<uint16_t>(n + pdu->sr_bits);
      uci.harq = {0, static_cast<uint16_t>(n), no_crc, present};
      uci.sr = {static_cast<uint16_t>(n), pdu->sr_bits, no_crc, present};
      uci.csi1 = {at_csi, pdu->csi1_bits, no_crc, present};
    }
    const UciResult result = harq->on_uci(uci);
    ASSERT_EQ(result.acks.size(), n);
    const bool all = received == (1U << n) - 1;
    if (result.cqi && *result.cqi != cqi) {
      ASSERT_TRUE(result.cqi_in_doubt) << n << " " << received << " " << cqi;
      ++n_wrong_cqis;
    }
    if (cqi % 2 != 0 && all) {
      ASSERT_FALSE(result.cqi_in_doubt);
    }
    for (uint32_t i = 0; i < n; ++i) {
      const bool was_received = (received >> i & 1U) != 0;
      ASSERT_TRUE(!result.acks[i].ok || was_received)
          << "slot " << ul_slot << ", " << n_busy << " busy, received " << received << ", DCI "
          << i;
      if (all) {
        // Up to three DCIs are on F, where the UE could answer to the first i of them; the fourth
        // is on E, where it could have nothing but the CSI.
        const uint32_t n_zeros = n == 4 ? 4 : n - i;
        const bool doubtful = has_csi && (n == 4 || i != 0) && cqi % (1U << n_zeros) == 0;
        ASSERT_EQ(result.acks[i].ok, !doubtful) << n << " " << i << " " << cqi;
        n_doubted += doubtful ? 1U : 0U;
      }
    }
    entity(0).reset(1000);
    for (const uint16_t ue : {uint16_t{6}, uint16_t{12}}) entity(ue).reset(entity(ue).rnti());
  };
  for (const int ul_slot : {8, 18, 9}) {  // SR and CSI, SR, nothing
    for (uint32_t n_busy = 0; n_busy <= 2; ++n_busy) {
      for (uint32_t received = 0; received < 16; ++received) {
        for (const bool sr : {false, true}) {
          for (uint32_t cqi = 0; cqi < (ul_slot == 8 ? 16U : 1U); ++cqi) {
            run(ul_slot, n_busy, received, sr, cqi);
            if (HasFatalFailure()) return;
          }
        }
      }
    }
  }
  EXPECT_EQ(n_seen.count(1), 1U);  // two of the three places on format 0 are taken
  EXPECT_EQ(n_seen.count(4), 1U);
  EXPECT_GT(n_doubted, 0U);
  EXPECT_GT(n_read_short, 100U);
  EXPECT_GT(n_wrong_cqis, 0U);
}

// --- Slots that were not on the air ------------------------------------------------------------

TEST_P(PucchTest, LostSlotShortensTheCodebook) {
  add_ue(0);
  for (int dl = 0; dl < 3; ++dl) ASSERT_TRUE(send(0, dl));
  const auto shape_of_two = last.shape;
  entity(0).on_dl_lost(slot(2));  // the last one: two bits, on the resource of the second DCI
  const phy::UlTtiRequest request = build(8);
  ASSERT_EQ(request.pucch.size(), 1U);
  EXPECT_EQ(request.pucch[0].harq_bits, 2);
  EXPECT_EQ(request.pucch[0].format, 0);
  EXPECT_NE(request.pucch[0].start_prb, shape_of_two.first_hop_rb);
}

TEST_P(PucchTest, LostSlotInBetweenIsANack) {
  add_ue(0);
  for (int dl = 0; dl < 3; ++dl) ASSERT_TRUE(send(0, dl));
  entity(0).on_dl_lost(slot(1));
  const phy::UlTtiRequest request = build(8);
  ASSERT_EQ(request.pucch.size(), 1U);
  EXPECT_EQ(request.pucch[0].harq_bits, 3);
  // Bits 0 and 2 belong to processes 0 and 2; process 1 waits already.
  phy::UciEntry uci{};
  uci.handle = request.pucch[0].handle;
  uci.harq = {0, 3, phy::CrcStatus::NotPresent, {phy::DetState::Present, 0}};
  uci.payload[0] = 0b1010'0000;
  const UciResult result = harq->on_uci(uci);
  ASSERT_EQ(result.acks.size(), 2U);
  EXPECT_EQ(result.acks[0].harq_id, 0);
  EXPECT_TRUE(result.acks[0].ok);
  EXPECT_EQ(result.acks[1].harq_id, 2);
  EXPECT_TRUE(result.acks[1].ok);
}

TEST_P(PucchTest, AllSlotsLost) {
  add_ue(0);
  ASSERT_TRUE(send(0, 0));
  entity(0).on_dl_lost(slot(0));
  EXPECT_TRUE(build(8).pucch.empty());
  EXPECT_EQ(harq->open_records(), 0U);
}

// A DL TB is given up after 4 NACKs only if one of them was the answer to its own DCI: that of the
// last DCI on a resource of its own. The first of two can be the filling for a missed DCI.
TEST_P(PucchTest, WhichNackProvesTheDci) {
  add_ue(0);
  const auto answer = [&](const phy::UlTtiRequest& request) {
    phy::UciEntry uci{};
    uci.harq.detection.state = phy::DetState::Present;
    if (!request.pucch.empty()) {
      uci.handle = request.pucch[0].handle;
      uci.harq.n_bits = request.pucch[0].harq_bits;
    } else {
      uci.handle = request.pusch[0].handle;
      uci.harq.n_bits = request.pusch[0].uci.harq_bits;
    }
    return harq->on_uci(uci);
  };
  const auto repeat = [&](uint8_t harq_id, int dl_slot) {
    const auto place = pucch.find_ack(UeIndex{0}, slot(dl_slot));
    entity(0).repeat_dl(harq_id, slot(dl_slot));
    pucch.add_ack(UeIndex{0}, *place, harq_id);
  };
  ASSERT_TRUE(send(0, 0));
  ASSERT_TRUE(send(0, 1));
  for (int period = 0; period < 6; ++period) {
    const UciResult result = answer(build(10 * period + 8));
    // Process 1 has the last DCI and goes after the fourth NACK; then process 0 has it.
    ASSERT_EQ(result.acks.size(), period < 4 ? 2U : 1U);
    EXPECT_EQ(result.acks[0].given_up, period == 4) << period;
    if (period < 4) {
      EXPECT_EQ(result.acks[1].given_up, period == 3) << period;
    }
    if (period == 4) break;
    for (int i = 1; i <= 10; ++i) pucch.advance(slot(10 * period + i));
    repeat(0, 10 * period + 10);
    if (period < 3) repeat(1, 10 * period + 11);
  }

  // On a PUSCH the UE fills up to the UL DAI: never a proof.
  for (int i = 1; i <= 10; ++i) pucch.advance(slot(40 + i));
  ASSERT_TRUE(send(0, 50));
  for (int period = 5; period < 11; ++period) {
    grant(0, 10 * period + 3, 10 * period + 8, {20, 5}, true);
    EXPECT_FALSE(answer(build(10 * period + 8)).acks[0].given_up) << period;
    entity(0).release_ul(0);
    for (int i = 1; i <= 10; ++i) pucch.advance(slot(10 * period + i));
    repeat(0, 10 * period + 10);
  }
  EXPECT_TRUE(answer(build(118)).acks[0].given_up);
}

// The fourth DCI leads to the place of the CSI, where the UE sends without it, too. A NACK there
// proves nothing: the TB is given up after 8 of them and not after 4.
TEST_P(PucchTest, NackOnTheCsiPlaceProvesNoDci) {
  add_ue(0, true);
  for (int round = 0; round < 8; ++round) {
    const int start = 40 * round;
    for (int i = 1; round != 0 && i <= 40; ++i) pucch.advance(slot(start - 40 + i));
    for (int dl = 0; dl < 3; ++dl) ASSERT_TRUE(send(0, start + dl));  // processes 0, 1, 2
    if (round == 0) {
      ASSERT_TRUE(send(0, 3));
    } else {
      const auto place = pucch.find_ack(UeIndex{0}, slot(start + 3));
      ASSERT_TRUE(place.has_value());
      ASSERT_EQ(place->shape.first_hop_rb, 2);  // E
      entity(0).repeat_dl(3, slot(start + 3));
      pucch.add_ack(UeIndex{0}, *place, 3);
    }
    const phy::UlTtiRequest request = build(start + 8);
    ASSERT_EQ(request.pucch.size(), 1U);
    ASSERT_EQ(request.pucch[0].harq_bits, 4);
    // Three ACKs, a NACK, a negative SR and CQI 15, which leaves no doubt about the ACKs
    const phy::Detection present{phy::DetState::Present, 0};
    phy::UciEntry uci{};
    uci.handle = request.pucch[0].handle;
    uci.harq = {0, 4, phy::CrcStatus::NotPresent, present};
    uci.sr = {4, 1, phy::CrcStatus::NotPresent, present};
    uci.csi1 = {5, 4, phy::CrcStatus::NotPresent, present};
    uci.payload[0] = 0b1110'0111;
    uci.payload[1] = 0b1000'0000;
    const UciResult result = harq->on_uci(uci);
    ASSERT_EQ(result.acks.size(), 4U);
    for (size_t i = 0; i < 3; ++i) EXPECT_TRUE(result.acks[i].ok) << i;
    EXPECT_EQ(result.acks[3].harq_id, 3);
    EXPECT_FALSE(result.acks[3].ok);
    ASSERT_EQ(result.acks[3].given_up, round == 7) << round;
  }
}

// --- PUSCH in the slot -------------------------------------------------------------------------

TEST_P(PucchTest, UciGoesOnThePusch) {
  add_ue(0, true);
  for (int dl = 0; dl < 3; ++dl) ASSERT_TRUE(send(0, dl));
  EXPECT_EQ(pucch.ul_dai(UeIndex{0}, slot(8)), 2);
  EXPECT_EQ(pucch.ul_dai(UeIndex{0}, slot(9)), 3);  // no HARQ-ACK there
  grant(0, 3, 8, {0, n()}, true);
  const phy::UlTtiRequest request = build(8);
  EXPECT_TRUE(request.pucch.empty());
  ASSERT_EQ(request.pusch.size(), 1U);
  EXPECT_EQ(request.pusch[0].uci.harq_bits, 3);
  EXPECT_EQ(request.pusch[0].uci.csi1_bits, 4);
  EXPECT_EQ(request.pusch[0].uci.beta_offset_harq, configs[0].pusch.beta_offset_harq[1]);
  EXPECT_EQ(request.pusch[0].uci.beta_offset_csi1, 13);
  EXPECT_EQ(request.pusch[0].uci.alpha_scaling, 3);
  EXPECT_EQ(request.pusch_due, slot(13));
}

// TS 38.213 V17.14.0 9.1.3.2: the DAI of DCI 0_1 gives the size, whatever the UE has received.
TEST_P(PucchTest, LostSlotAndUlDai) {
  add_ue(0);
  for (int dl = 0; dl < 3; ++dl) ASSERT_TRUE(send(0, dl));
  grant(0, 3, 8, {10, 5}, true);
  entity(0).on_dl_lost(slot(2));
  const phy::UlTtiRequest request = build(8);
  ASSERT_EQ(request.pusch.size(), 1U);
  EXPECT_EQ(request.pusch[0].uci.harq_bits, 3);
}

// DCI 0_0 has no DAI, so a missed DCI for a PDSCH would shorten the HARQ-ACK without a sign: such a
// PUSCH and a HARQ-ACK of the same UE are never in one slot, whichever comes first.
TEST_P(PucchTest, NoAckWithDci00) {
  add_ue(0, true);
  add_ue(1);
  const auto is_free = [&](uint16_t ue, int ul_slot, bool has_ul_dai) {
    const rt::RtScope scope;
    return !grid.pusch_free(slot(ul_slot), entity(ue), slot(3), has_ul_dai).empty();
  };
  EXPECT_TRUE(is_free(0, 8, false));  // SR and CSI are no obstacle
  ASSERT_TRUE(send(0, 3));
  EXPECT_TRUE(is_free(0, 8, true));
  EXPECT_FALSE(is_free(0, 8, false));
  EXPECT_TRUE(is_free(0, 9, false));
  EXPECT_TRUE(is_free(1, 8, false));
  grant(0, 3, 9, {30, 5}, false);
  EXPECT_FALSE(send(0, 4));  // slot 9
  const phy::UlTtiRequest request = build(9);
  ASSERT_EQ(request.pusch.size(), 1U);
  EXPECT_EQ(request.pusch[0].uci.harq_bits, 0);
  entity(0).reset(1000);  // the UE has forgotten the PDSCH
  EXPECT_TRUE(is_free(0, 8, false));
}

// TS 38.213 V17.14.0 9: no PDSCH after the grant if its HARQ-ACK goes on that PUSCH
TEST_P(PucchTest, NoAckAfterTheGrant) {
  add_ue(0);
  ASSERT_TRUE(send(0, 0));
  grant(0, 1, 8, {10, 5}, true);
  EXPECT_FALSE(send(0, 1));
  EXPECT_FALSE(send(0, 3));
  EXPECT_TRUE(send(0, 4));  // slot 9
  add_ue(1);
  EXPECT_TRUE(send(1, 1));  // another UE
}

// --- The band ----------------------------------------------------------------------------------

// 2.13 with 2.2: the whole carrier only if nobody else has a PUCCH and nobody can get one
TEST_P(PucchTest, PuschRegion) {
  add_ue(0);
  add_ue(1);
  const RbMask band = RbMask::range(4, n() - 8U);
  const RbMask whole = RbMask::range(0, n());
  for (int dl = 0; dl <= 6; ++dl) {
    EXPECT_EQ(grid.pusch_free(slot(8), entity(0), slot(dl)), dl >= 3 ? whole : band) << dl;
  }
  EXPECT_EQ(grid.pusch_free(slot(9), entity(0), slot(6)), band);
  EXPECT_EQ(grid.pusch_free(slot(9), entity(0), slot(7)), whole);
  // Slot 19 has PRACH on PRB 4-15.
  EXPECT_EQ(grid.pusch_free(slot(19), entity(0), slot(16)), RbMask::range(16, n() - 20U));
  EXPECT_EQ(grid.pusch_free(slot(19), entity(0), slot(17)), RbMask::range(16, n() - 16U));
  // Its own HARQ-ACK goes on the PUSCH, that of another UE does not.
  ASSERT_TRUE(send(0, 3));
  EXPECT_EQ(grid.pusch_free(slot(8), entity(0), slot(3)), whole);
  EXPECT_EQ(grid.pusch_free(slot(8), entity(1), slot(3)), band);
  EXPECT_EQ(grid.pusch_free(slot(8), harq->ra(0), slot(3)), band);
}

TEST_P(PucchTest, CodeBlocksAndPuschLimits) {
  add_ue(0);
  add_ue(1);
  EXPECT_EQ(grid.cb_left(slot(8)), 14U);
  grant(0, 3, 8, {10, 5}, true);
  EXPECT_EQ(grid.cb_left(slot(8)), 13U);
  EXPECT_TRUE(grid.pusch_free(slot(8), entity(0), slot(4)).empty());  // one for each UE
  EXPECT_FALSE(grid.pusch_free(slot(8), entity(1), slot(4)).test(12));
  EXPECT_TRUE(grid.pusch_free(slot(8), entity(1), slot(4)).test(15));
  EXPECT_NE(grid.pusch_of(slot(8), entity(0)), nullptr);
  entity(0).release_all();  // the grant is void, but its RBs stay taken: the UE will send
  EXPECT_EQ(grid.pusch_of(slot(8), entity(0)), nullptr);
  EXPECT_FALSE(grid.pusch_free(slot(8), entity(1), slot(4)).test(12));
  EXPECT_TRUE(build(8).pusch.empty());
}

// A grant whose process was given up before its slot: no PuschPdu, but the UE sends all the same.
TEST_P(PucchTest, GrantOfAReleasedProcess) {
  add_ue(0);
  add_ue(1);
  grant(0, 3, 8, {10, 5}, true);
  entity(0).release_ul(0);
  EXPECT_FALSE(grid.pusch_free(slot(8), entity(1), slot(4)).test(12));
  EXPECT_FALSE(send(0, 3));  // it has the grant (TS 38.213 V17.14.0 9)
  const phy::UlTtiRequest request = build(8);
  EXPECT_TRUE(request.pusch.empty());
  ASSERT_EQ(request.harq_release.size(), 1U);
  EXPECT_EQ(request.harq_release[0].harq_mask, 1U);
}

// The UE has the grant of a process that was released, so its HARQ-ACK and CSI go on that PUSCH and
// not where a PUCCH would be. Nobody listens: the TBs come again.
TEST_P(PucchTest, UciOnThePuschOfAReleasedProcess) {
  add_ue(0, true);
  ASSERT_TRUE(send(0, 1));
  ASSERT_TRUE(send(0, 2));
  EXPECT_EQ(entity(0).dl_repeat(), 0U);
  grant(0, 3, 8, {10, 5}, true);
  entity(0).release_ul(0);
  const phy::UlTtiRequest request = build(8);
  EXPECT_TRUE(request.pusch.empty());
  EXPECT_TRUE(request.pucch.empty());
  EXPECT_EQ(entity(0).dl_repeat(), 0b11U);
  EXPECT_EQ(entity(0).repeat_dl(0, slot(10)).rv, 0);
  EXPECT_EQ(harq->open_records(), 0U);
}

// --- Changes of a UE ---------------------------------------------------------------------------

TEST_P(PucchTest, ReleaseAndReturnOfPeriodicResources) {
  add_ue(0, true);
  EXPECT_TRUE(pucch.has_srs(UeIndex{0}));
  pucch.release_periodic(UeIndex{0});
  EXPECT_FALSE(pucch.has_srs(UeIndex{0}));
  EXPECT_TRUE(build(8).pucch.empty());
  EXPECT_EQ(grid.pucch_users(slot(18)).ues, 0U);
  EXPECT_TRUE(send(0, 0));  // HARQ-ACK resources stay (2.6)
  pucch.set_ue(UeIndex{0}, configs[0], nullptr);
  EXPECT_EQ(build(18).pucch.size(), 1U);
}

// The DCIs have chosen a resource of the second set because of the CSI, so the HARQ-ACK stays there
// when SR and CSI are released. With one bit alone it would move to a place that nobody has kept.
TEST_P(PucchTest, ReleaseAfterTheDciChangesNothing) {
  add_ue(0, true);
  ASSERT_TRUE(send(0, 3));
  const AckPlace place = last;
  pucch.release_periodic(UeIndex{0});
  const phy::UlTtiRequest request = build(8);
  ASSERT_EQ(request.pucch.size(), 1U);
  const phy::PucchPdu& pdu = request.pucch[0];
  EXPECT_EQ(pdu.format, 2);
  EXPECT_EQ(pdu.start_prb, place.shape.first_hop_rb);
  EXPECT_EQ(pdu.harq_bits, 1);
  EXPECT_EQ(pdu.sr_bits, 1);
  EXPECT_EQ(pdu.csi1_bits, 4);
}

// The fourth DCI has given the UE the place of its CSI for the HARQ-ACK. Without the CSI the place
// stays taken: the UE sends there.
TEST_P(PucchTest, ReleaseKeepsThePlaceThatADciHasGiven) {
  add_ue(0, true);
  for (int dl = 0; dl < 4; ++dl) ASSERT_TRUE(send(0, dl));
  ASSERT_EQ(last.shape.first_hop_rb, 2);  // E
  pucch.release_periodic(UeIndex{0});
  EXPECT_FALSE(grid.is_pucch_free(slot(8), last.shape));
  const phy::UlTtiRequest request = build(8);
  ASSERT_EQ(request.pucch.size(), 1U);
  EXPECT_EQ(request.pucch[0].start_prb, last.shape.first_hop_rb);
  EXPECT_EQ(request.pucch[0].harq_bits, 4);
}

// ReconfigureUe and ActivateConfig with the same resources must not touch what goes on.
TEST_P(PucchTest, SameConfigurationKeepsOccasions) {
  add_ue(0, true);
  ASSERT_TRUE(send(0, 0));
  grant(0, 13, 18, {0, n()}, true);  // also over its own SR place
  const UeL2Config copy = configs[0];
  pucch.set_ue(UeIndex{0}, configs[0], &copy);
  pucch.set_ue(UeIndex{0}, copy, nullptr);
  const phy::UlTtiRequest request = build(8);
  ASSERT_EQ(request.pucch.size(), 1U);
  EXPECT_EQ(request.pucch[0].harq_bits, 1);
  EXPECT_EQ(request.pucch[0].sr_bits, 1);
  EXPECT_EQ(request.pucch[0].csi1_bits, 4);
  EXPECT_EQ(grid.pucch_users(slot(18)).ues, 1U);
}

// Both configurations are served between ReconfigureUe and ActivateConfig (10.3).
TEST_P(PucchTest, PreparedConfigurationIsServed) {
  UeL2Config other = configs[0];
  configs[0].csi.enabled = false;
  add_ue(0, true);
  EXPECT_EQ(build(8).pucch[0].csi1_bits, 0);
  pucch.set_ue(UeIndex{0}, configs[0], &other);
  EXPECT_EQ(build(48 - 40).pucch[0].csi1_bits, 4);
  pucch.set_ue(UeIndex{0}, configs[0], nullptr);
  EXPECT_EQ(build(8).pucch[0].csi1_bits, 0);
}

// In between the UE has the SR of either one. If only one of them is in the slot, the gNB asks for
// its bit, and a UE without it sends the CSI one bit earlier: CQI 7 reads as 14.
TEST_P(PucchTest, CqiWhileTheSrIsInDoubt) {
  const UeL2Config every_10 = configs[0];
  UeL2Config every_40 = every_10;
  every_40.sr.period_slots = 40;
  UeL2Config in_slot_9 = every_10;
  in_slot_9.sr.offset_slots = 9;
  UeL2Config without = every_10;
  without.sr.enabled = false;
  entity(0).open(1000, 16, 16, 4);
  const auto expect = [&](const UeL2Config& active, const UeL2Config* prepared, bool ue_has_sr,
                          uint8_t cqi, bool in_doubt) {
    pucch.set_ue(UeIndex{0}, active, prepared);
    const phy::UlTtiRequest request = build(8);
    ASSERT_EQ(request.pucch.size(), 1U);
    const phy::PucchPdu& pdu = request.pucch[0];
    ASSERT_EQ(pdu.csi1_bits, 4);
    const phy::Detection present{phy::DetState::Present, 0};
    phy::UciEntry uci{};
    uci.handle = pdu.handle;
    uci.sr = {0, pdu.sr_bits, phy::CrcStatus::NotPresent, present};
    uci.csi1 = {pdu.sr_bits, pdu.csi1_bits, phy::CrcStatus::NotPresent, present};
    uci.payload[0] = ue_has_sr ? 0b0011'1000 : 0b0111'0000;  // a negative SR; CQI 7
    const UciResult result = harq->on_uci(uci);
    EXPECT_EQ(result.cqi, cqi);
    EXPECT_EQ(result.cqi_in_doubt, in_doubt);
  };
  const UeL2Config copy = every_10;
  expect(every_10, &copy, true, 7, false);
  expect(every_10, &every_40, true, 7, false);  // slot 8 has both
  expect(every_10, &in_slot_9, true, 7, true);
  expect(every_10, &in_slot_9, false, 14, true);
  expect(in_slot_9, nullptr, false, 7, false);  // ActivateConfig
  expect(without, &every_10, false, 14, true);
  expect(every_10, nullptr, true, 7, false);
  expect(every_10, &without, false, 14, true);
}

// Between ReconfigureUe and ActivateConfig nobody knows whether the UE has CSI reports. They decide
// on the resource set of a HARQ-ACK and on the REs of a PUSCH, so it gets neither in such a slot.
TEST_P(PucchTest, NothingWhileTheCsiIsInDoubt) {
  add_ue(0, true);
  pucch.release_periodic(UeIndex{0});  // the UE has lost them and says so
  EXPECT_TRUE(pucch.find_ack(UeIndex{0}, slot(3)));
  UeL2Config other = configs[0];
  other.csi.offset_slots = 9;
  const auto is_open = [&](int dl_slot, int ul_slot) {
    const bool ack = pucch.find_ack(UeIndex{0}, slot(dl_slot)).has_value();
    EXPECT_EQ(ack, !grid.pusch_free(slot(ul_slot), entity(0), slot(dl_slot)).empty());
    return ack;
  };
  pucch.set_ue(UeIndex{0}, configs[0], &other);
  EXPECT_FALSE(is_open(3, 8));  // the active one, slot 8
  EXPECT_FALSE(is_open(4, 9));  // the prepared one, slot 9
  for (int i = 1; i <= 10; ++i) pucch.advance(slot(i));
  EXPECT_TRUE(is_open(13, 18));
  EXPECT_TRUE(is_open(14, 19));
  for (int i = 11; i <= 40; ++i) pucch.advance(slot(i));
  EXPECT_FALSE(is_open(43, 48));  // slots that have come into the grid since then
  EXPECT_FALSE(is_open(44, 49));

  // Resources lost once more: the message with the prepared one may still be on its way.
  pucch.release_periodic(UeIndex{0});
  EXPECT_FALSE(is_open(43, 48));
  EXPECT_FALSE(is_open(44, 49));

  pucch.set_ue(UeIndex{0}, other, nullptr);
  EXPECT_TRUE(is_open(43, 48));
  EXPECT_TRUE(is_open(44, 49));
  ASSERT_TRUE(send(0, 44));
  const phy::UlTtiRequest request = build(49);
  ASSERT_EQ(request.pucch.size(), 1U);
  EXPECT_EQ(request.pucch[0].harq_bits, 1);
  EXPECT_EQ(request.pucch[0].csi1_bits, 4);

  add_ue(1, true);  // another UE is not concerned
  pucch.set_ue(UeIndex{0}, other, &configs[0]);
  EXPECT_TRUE(pucch.find_ack(UeIndex{1}, slot(43)));
  // The doubt goes with the UE.
  pucch.remove_ue(UeIndex{0});
  entity(0).close();
  add_ue(0);
  EXPECT_TRUE(is_open(43, 48));
}

// The CSI comes back when its place has been given away, here with the band of the slot. The UE
// sends it all the same, or puts it on a PUSCH, so it must get nothing else there.
TEST_P(PucchTest, NothingWhereTheCsiWasLeftOut) {
  add_ue(1);
  grant(1, 6, 8, {0, 2}, true);
  add_ue(0, true);  // CSI in slot 8, 48 and so on
  EXPECT_FALSE(pucch.find_ack(UeIndex{0}, slot(3)));
  EXPECT_TRUE(grid.pusch_free(slot(8), entity(0), slot(6)).empty());
  EXPECT_TRUE(pucch.find_ack(UeIndex{0}, slot(4)));  // slot 9
  EXPECT_FALSE(grid.pusch_free(slot(9), entity(0), slot(6)).empty());
  for (int i = 1; i <= 40; ++i) pucch.advance(slot(i));
  EXPECT_TRUE(pucch.find_ack(UeIndex{0}, slot(43)));  // with the CSI
}

// A PUSCH has got the band while nobody had a PUCCH in the slot. The SR and CSI of a UE that comes
// after that leave it alone, although their RBs may be free (2.2).
TEST_P(PucchTest, OccasionsStayOutOfAGivenBand) {
  add_ue(1);
  add_ue(2);
  grant(1, 6, 8, {0, 2}, true);
  grant(2, 7, 9, {20, 5}, true);
  add_ue(0, true);
  EXPECT_TRUE(build(8).pucch.empty());
  EXPECT_EQ(grid.pucch_users(slot(8)).ues, 0U);
  EXPECT_EQ(build(18).pucch.size(), 1U);
  add_ue(7, true);  // SR in slot 9, where the PUSCH is outside of the band
  EXPECT_EQ(build(9).pucch.size(), 1U);
}

// The prepared configuration has the same resource with another period: the place is taken, but by
// the UE itself. After ActivateConfig the occasions of both slots are served without a gap.
TEST_P(PucchTest, SamePlaceInBothConfigurations) {
  for (const bool longer : {true, false}) {
    UeL2Config other = configs[0];
    UeL2Config& changed = longer ? other : configs[0];
    changed.sr.period_slots = 40;   // and not 10
    changed.csi.period_slots = 80;  // and not 40
    changed.csi.offset_slots = 48;
    const UeL2Config active = configs[0];
    entity(0).open(1000, 16, 16, 4);
    pucch.set_ue(UeIndex{0}, active, nullptr);
    pucch.set_ue(UeIndex{0}, active, &other);
    EXPECT_EQ(build(8).pucch.size(), 1U);
    pucch.set_ue(UeIndex{0}, other, nullptr);
    for (int ul_slot = 8; ul_slot < 40; ul_slot += 10) {
      const phy::UlTtiRequest request = build(ul_slot);
      const bool sr = ul_slot == 8 || !longer;
      ASSERT_EQ(request.pucch.size(), sr ? 1U : 0U) << longer << " " << ul_slot;
      if (sr) {
        EXPECT_EQ(request.pucch[0].sr_bits, 1);
        EXPECT_EQ(request.pucch[0].csi1_bits, ul_slot == 8 ? 4 : 0) << ul_slot;
      }
    }
    // The places are given back with the last one.
    const auto place = [&](uint8_t id, uint16_t shifts) {
      const PucchResource& resource = other.pucch.resources[id];
      return PucchShape{.first_hop_rb = resource.start_rb,
                        .second_hop_rb = resource.second_hop_rb,
                        .n_rb = resource.format == 2 ? resource.n_rb : uint8_t{1},
                        .start_symbol = resource.start_symbol,
                        .n_symbols = resource.n_symbols,
                        .shifts = shifts};
    };
    EXPECT_FALSE(grid.is_pucch_free(slot(8), place(0, kAllShifts)));
    pucch.remove_ue(UeIndex{0});
    entity(0).close();
    for (int ul_slot = 8; ul_slot < 40; ul_slot += 10) {
      EXPECT_TRUE(grid.is_pucch_free(slot(ul_slot), place(0, kAllShifts))) << ul_slot;
      EXPECT_TRUE(grid.is_pucch_free(slot(ul_slot), place(4, kAllShifts))) << ul_slot;
      EXPECT_EQ(grid.pucch_users(slot(ul_slot)).ues, 0U);
    }
    configs[0] = make_test_ue(cell, 0);
  }
}

TEST_P(PucchTest, RemovedUeLeavesItsPlacesTaken) {
  add_ue(0);
  ASSERT_TRUE(send(0, 0));
  const AckPlace place = last;
  pucch.remove_ue(UeIndex{0});
  entity(0).close();
  EXPECT_FALSE(grid.is_pucch_free(slot(8), place.shape));
  add_ue(0);  // the next UE with this index
  ASSERT_TRUE(send(0, 1));
  EXPECT_EQ(last.dai, 0);
  EXPECT_NE(last.shape, place.shape);
  EXPECT_EQ(build(8).pucch.size(), 1U);
}

TEST_P(PucchTest, MacResetVoidsThePlan) {
  add_ue(0);
  ASSERT_TRUE(send(0, 0));
  entity(0).reset(2000);
  EXPECT_TRUE(build(8).pucch.empty());
  ASSERT_TRUE(send(0, 1));
  EXPECT_EQ(last.dai, 0);
  const phy::UlTtiRequest request = build(8);
  ASSERT_EQ(request.pucch.size(), 1U);
  EXPECT_EQ(request.pucch[0].rnti, 2000);
  EXPECT_EQ(request.pucch[0].harq_bits, 1);
}

// --- Common resources --------------------------------------------------------------------------

// 2.13 and TS 38.213 V17.14.0 9.2.1: r = floor(2 CCE / 8) + 2 PRI, r mod 8 <= 2
TEST_P(PucchTest, CommonResources) {
  struct Expected {
    int r;
    uint16_t first, second;
    uint8_t shift;
  };
  const auto last_rb = static_cast<uint16_t>(n() - 1);
  // CCE 0, then CCE 4
  const std::vector<std::vector<Expected>> expected = {
      {{0, 0, last_rb, 0}, {2, 0, last_rb, 8}, {8, last_rb, 0, 0}, {10, last_rb, 0, 8}},
      {{1, 0, last_rb, 4}, {9, last_rb, 0, 4}}};
  size_t access = 0;
  for (const uint8_t cce : {uint8_t{0}, uint8_t{4}}) {
    for (const Expected& row : expected[cce / 4]) {
      const auto place = pucch.find_common_ack(slot(3), cce);
      ASSERT_TRUE(place.has_value());
      EXPECT_EQ(2 * cce / 8 + 2 * place->pucch_resource, row.r);
      EXPECT_EQ(place->harq_timing, 4);
      EXPECT_EQ(place->ul_slot, slot(8));
      HarqEntity& entity = harq->ra(access);
      entity.open(static_cast<Rnti>(500 + access), 1, 1, 4);
      entity.start_dl(0, slot(3), HarqTb{});
      pucch.add_common_ack(entity, *place, 0);
      ++access;
    }
    EXPECT_FALSE(pucch.find_common_ack(slot(3), cce).has_value());
  }
  const phy::UlTtiRequest request = build(8);
  ASSERT_EQ(request.pucch.size(), 6U);
  size_t i = 0;
  for (const auto& rows : expected) {
    for (const Expected& row : rows) {
      const phy::PucchPdu& pdu = request.pucch[i++];
      EXPECT_EQ(pdu.format, 0);
      EXPECT_EQ(pdu.start_prb, row.first);
      EXPECT_EQ(pdu.second_hop_prb, row.second);
      EXPECT_EQ(pdu.start_symbol, 12);
      EXPECT_EQ(pdu.n_symbols, 2);
      EXPECT_EQ(pdu.initial_cyclic_shift, row.shift);
      EXPECT_EQ(pdu.harq_bits, 1);
      EXPECT_EQ(pdu.sr_bits, 0);
    }
  }
  EXPECT_FALSE(pucch.find_common_ack(slot(7), 0).has_value());  // no K1 for Msg4 in slot 7
}

// AddUe comes before Msg4: the UE has SR and CSI by then, but does not know it.
TEST_P(PucchTest, Msg4OfAConfiguredUe) {
  add_ue(0, true);
  const auto place = pucch.find_common_ack(slot(0), 0);
  ASSERT_TRUE(place.has_value());
  entity(0).start_dl(0, slot(0), HarqTb{});
  pucch.add_common_ack(entity(0), *place, 0);
  EXPECT_FALSE(send(0, 1));
  // A PUSCH would take the HARQ-ACK away from there (TS 38.213 V17.14.0 9).
  EXPECT_TRUE(grid.pusch_free(slot(8), entity(0), slot(3)).empty());
  EXPECT_FALSE(grid.pusch_free(slot(9), entity(0), slot(3)).empty());
  add_ue(1);
  EXPECT_FALSE(grid.pusch_free(slot(8), entity(1), slot(3)).empty());
  const phy::UlTtiRequest request = build(8);
  ASSERT_EQ(request.pucch.size(), 1U);
  EXPECT_EQ(request.pucch[0].start_symbol, 12);
  EXPECT_EQ(request.pucch[0].sr_bits, 0);
}

// The attach of a UE: Msg4 with its HARQ-ACK on a common resource, the bit lost, Msg4 again. The UE
// has it already and sends an SR; the PUSCH for that ends the contention, and from there on the
// scheduler may give the UE anything, while the second HARQ-ACK is still due.
TEST_P(PucchTest, PuschAfterARepeatedMsg4) {
  using AckState = HarqEntity::AckState;
  const UeIndex ue{0};
  const auto send_msg4 = [&](int dl_slot) {
    const rt::RtScope scope;
    const auto place = pucch.find_common_ack(slot(dl_slot), 0);
    GSTACK_ASSERT(place);
    if (entity(0).dl_repeat() != 0) {
      entity(0).repeat_dl(0, slot(dl_slot));
    } else {
      entity(0).start_dl(0, slot(dl_slot), HarqTb{});
    }
    pucch.add_common_ack(entity(0), *place, 0);
    return place->ul_slot;
  };
  const auto is_open = [&](int ul_slot, int dl_slot) {
    const rt::RtScope scope;
    const bool open = !grid.pusch_free(slot(ul_slot), entity(0), slot(dl_slot)).empty();
    EXPECT_EQ(open, !pucch.has_common_ack(ue, slot(ul_slot))) << ul_slot << " " << dl_slot;
    return open;
  };
  add_ue(0, true);
  add_ue(1);
  ASSERT_EQ(send_msg4(0), slot(8));
  EXPECT_FALSE(is_open(8, 1));
  EXPECT_TRUE(is_open(9, 1));
  EXPECT_FALSE(pucch.has_common_ack(UeIndex{1}, slot(8)));
  EXPECT_FALSE(grid.pusch_free(slot(8), entity(1), slot(1)).empty());

  for (int i = 1; i <= 10; ++i) pucch.advance(slot(i));
  entity(0).on_ack(0, AckState::Dtx, true);
  ASSERT_EQ(send_msg4(10), slot(18));
  for (int dl_slot = 11; dl_slot < 17; ++dl_slot) EXPECT_FALSE(is_open(18, dl_slot));
  EXPECT_FALSE(pucch.find_ack(ue, slot(13)).has_value());  // K1 = 5: slot 18
  // The PUSCH for the SR goes where no HARQ-ACK is due, and the PUCCH is still asked for.
  grant(0, 14, 19, {30, 5}, false);  // above the PRACH
  const phy::UlTtiRequest request = build(18);
  ASSERT_EQ(request.pucch.size(), 1U);
  EXPECT_EQ(request.pucch[0].start_symbol, 12);
  EXPECT_EQ(build(19).pusch.size(), 1U);

  // The slot of Msg4 was not on the air: the UE sends nothing there, and the slot is open.
  for (int i = 11; i <= 20; ++i) pucch.advance(slot(i));
  entity(0).on_ack(0, AckState::Dtx, true);
  ASSERT_EQ(send_msg4(20), slot(28));
  EXPECT_FALSE(is_open(28, 21));
  entity(0).on_dl_lost(slot(20));
  EXPECT_TRUE(is_open(28, 23));
  // A MAC reset ends it, too.
  ASSERT_EQ(send_msg4(21), slot(28));
  EXPECT_FALSE(is_open(28, 23));
  entity(0).reset(2000);
  EXPECT_TRUE(is_open(28, 23));
}

// Msg4 once more for a UE that may have applied its RRCSetup: it answers on the common resource or
// on its own one with the same indicator, and nobody else may have either.
TEST_P(PucchTest, Msg4OfAUeThatMayBeConfigured) {
  const auto find = [&](int dl_slot, uint16_t ue) {
    const rt::RtScope scope;
    return pucch.find_common_ack(slot(dl_slot), 0, UeIndex{ue});
  };
  add_ue(0, true);                       // SR in slots 8 and 18
  EXPECT_FALSE(find(0, 0).has_value());  // slot 8
  EXPECT_TRUE(pucch.find_common_ack(slot(0), 0).has_value());
  const int dl = 4;  // slot 9
  auto place = find(dl, 0);
  ASSERT_TRUE(place.has_value());
  EXPECT_EQ(place->ul_slot, slot(9));
  EXPECT_EQ(place->shape.start_symbol, 12);
  ASSERT_TRUE(place->own_shape.has_value());
  const PucchResource& own =
      configs[0].pucch.resources[configs[0].pucch.set0[place->pucch_resource]];
  EXPECT_EQ(place->own_shape->first_hop_rb, own.start_rb);
  EXPECT_EQ(place->own_shape->start_symbol, own.start_symbol);

  // Another UE of the group has that resource: the next indicator. After that there is none, since
  // the first set has no fourth resource.
  add_ue(6);
  ASSERT_TRUE(send(6, dl));
  EXPECT_EQ(last.shape, *place->own_shape);
  place = find(dl, 0);
  ASSERT_TRUE(place.has_value());
  EXPECT_EQ(place->pucch_resource, 1);
  EXPECT_NE(*place->own_shape, last.shape);
  add_ue(12);
  ASSERT_TRUE(send(12, dl));
  EXPECT_FALSE(find(dl, 0).has_value());
  EXPECT_TRUE(pucch.find_common_ack(slot(dl), 0).has_value());

  // Both places are taken from there on, but only one is asked for.
  for (int i = 1; i <= 10; ++i) pucch.advance(slot(i));
  place = find(dl + 10, 0);
  ASSERT_TRUE(place.has_value());
  entity(0).start_dl(0, slot(dl + 10), HarqTb{});
  {
    const rt::RtScope scope;
    pucch.add_common_ack(entity(0), *place, 0);
  }
  EXPECT_FALSE(grid.is_pucch_free(slot(19), place->shape));
  EXPECT_FALSE(grid.is_pucch_free(slot(19), *place->own_shape));
  ASSERT_TRUE(send(6, dl + 10));
  EXPECT_NE(last.shape, *place->own_shape);
  const phy::UlTtiRequest request = build(19);
  ASSERT_EQ(request.pucch.size(), 2U);
  EXPECT_EQ(request.pucch[0].start_symbol, 12);
  EXPECT_EQ(request.pucch[1].rnti, 1006);
  // The slot of the SR is free of the HARQ-ACK, so the SR is asked for.
  const phy::UlTtiRequest with_sr = build(18);
  ASSERT_EQ(with_sr.pucch.size(), 1U);
  EXPECT_EQ(with_sr.pucch[0].rnti, 1000);
  EXPECT_EQ(with_sr.pucch[0].sr_bits, 1);
}

// Either one of SR and CSI keeps the HARQ-ACK of a repeated Msg4 out of its slot.
TEST_P(PucchTest, RepeatedMsg4AndASingleOccasion) {
  const auto finds = [&](int dl_slot) {
    const rt::RtScope scope;
    return pucch.find_common_ack(slot(dl_slot), 0, UeIndex{0}).has_value();
  };
  configs[0].csi.enabled = false;
  add_ue(0, true);
  EXPECT_FALSE(finds(0));   // SR in slot 8
  EXPECT_TRUE(finds(4));    // slot 9
  EXPECT_FALSE(finds(10));  // SR in slot 18
  pucch.remove_ue(UeIndex{0});
  entity(0).close();
  configs[0] = make_test_ue(cell, 0);
  configs[0].sr.enabled = false;
  add_ue(0, true);
  EXPECT_FALSE(finds(0));  // CSI in slot 8 of 40
  EXPECT_TRUE(finds(10));
}

// --- The request -------------------------------------------------------------------------------

TEST_P(PucchTest, OrderOfThePuschs) {
  for (uint16_t ue = 0; ue < 4; ++ue) add_ue(ue);
  const auto add = [&](HarqEntity& sender, PuschGrant::Rank rank, uint16_t start) {
    sender.start_ul(0, slot(3), slot(8), HarqTb{});
    PuschGrant pusch{};
    pusch.rank = rank;
    pusch.entity = &sender;
    pusch.granted_in = slot(3);
    pusch.has_dai = true;
    pusch.pdu.rnti = sender.rnti();
    pusch.pdu.freq = {phy::kFreqAllocRange, start, 2, {}};
    pusch.pdu.n_symbols = 14;
    grid.add_pusch(slot(8), pusch);
  };
  ASSERT_TRUE(send(2, 0));
  add(entity(0), PuschGrant::Rank::NewData, 10);
  add(entity(1), PuschGrant::Rank::Repetition, 12);
  add(entity(2), PuschGrant::Rank::NewData, 14);  // with UCI
  harq->ra(0).open(77, 1, 1, 4);
  add(harq->ra(0), PuschGrant::Rank::Msg3, 16);
  add(entity(3), PuschGrant::Rank::NewData, 18);
  const phy::UlTtiRequest request = build(8);
  std::vector<uint16_t> rntis;
  for (const phy::PuschPdu& pdu : request.pusch) rntis.push_back(pdu.rnti);
  EXPECT_EQ(rntis, (std::vector<uint16_t>{77, 1002, 1001, 1000, 1003}));
}

TEST_P(PucchTest, ReleasesAndEmptySlots) {
  add_ue(0);
  entity(0).release_all();
  phy::UlTtiRequest request = build(7);  // the special slot has a request, too
  EXPECT_EQ(request.slot, slot(7));
  EXPECT_TRUE(request.pusch.empty() && request.pucch.empty());
  ASSERT_EQ(request.harq_release.size(), 1U);
  EXPECT_EQ(request.harq_release[0].harq_mask, 0xFFFF);
}

// --- Order of UL grants, 2.2 -------------------------------------------------------------------

class UlOrderTest : public testing::Test {
 protected:
  UlOrderTest() { entity.open(1000, 16, 16, 4); }
  static SlotPoint slot(int n) { return slot_point(kFrame + n); }
  // Slot, K2; {0, 0}: none
  std::pair<int, int> next(int dl) {
    const rt::RtScope scope;
    const auto found = next_ul_slot(layout, entity, slot(dl), &ue);
    if (!found) return {0, 0};
    return {slot_distance(found->ul_slot, slot(0)), found->alloc.k};
  }
  void grant(int dl, int ul, uint8_t harq_id) {
    entity.start_ul(harq_id, slot(dl), slot(ul), HarqTb{});
  }

  CellConfig cell = make_test_cell({});
  CellLayout layout = make_cell_layout(cell).value();
  UeL2Config ue = make_test_ue(cell, 0);
  HarqReleaseQueue releases;
  HarqEntity entity{{HarqOwner::Kind::Ue, 0}, releases};
};

// Rule 2: slot 8 before slot 9; the K2 of the table in 2.2
TEST_F(UlOrderTest, FirstUlSlotFirst) {
  const std::vector<std::pair<int, int>> expected = {{8, 8}, {8, 7}, {8, 6}, {8, 5}, {8, 4},
                                                     {8, 3}, {8, 2}, {9, 2}, {0, 0}, {0, 0}};
  for (int dl = 0; dl < 10; ++dl) {
    EXPECT_EQ(next(dl), expected[static_cast<size_t>(dl)]) << dl;
  }
  EXPECT_TRUE(next_ul_slot(layout, entity, slot(6), &ue)->last);
  EXPECT_FALSE(next_ul_slot(layout, entity, slot(5), &ue)->last);
}

// Rules 1 and 4
TEST_F(UlOrderTest, AfterAGrant) {
  grant(3, 8, 0);
  EXPECT_EQ(next(3), std::make_pair(0, 0));  // one grant in a DL slot
  EXPECT_EQ(next(4), std::make_pair(9, 5));
  grant(5, 9, 1);
  EXPECT_EQ(next(6), std::make_pair(0, 0));
  EXPECT_EQ(next(7), std::make_pair(0, 0));
}

// Only every other UL slot, as for a UE that gets DCI 0_0 only: the K2 to slot 9 from the first DL
// slot on that has one, and the same rules as before.
TEST_F(UlOrderTest, OnlySomeUlSlots) {
  uint64_t odd = 0;
  for (size_t place = 9; place < kGridSlots; place += 10) odd |= uint64_t{1} << place;
  const auto next_odd = [&](int dl) {
    const auto found = next_ul_slot(layout, entity, slot(dl), &ue, odd);
    return found ? std::make_pair(slot_distance(found->ul_slot, slot(0)), found->last)
                 : std::make_pair(0, false);
  };
  EXPECT_EQ(next_odd(0), std::make_pair(0, false));  // K2 would be 9
  for (int dl = 1; dl <= 7; ++dl) EXPECT_EQ(next_odd(dl), std::make_pair(9, dl == 7)) << dl;
  grant(3, 9, 0);
  EXPECT_EQ(next_odd(4), std::make_pair(0, false));
  EXPECT_EQ(next_odd(13), std::make_pair(0, false));  // waits for the result of slot 9
  EXPECT_EQ(next_odd(17), std::make_pair(19, true));
  entity.on_pusch(0, {phy::DetState::Present, true, false});
  EXPECT_EQ(next_odd(13), std::make_pair(19, false));
}

// Rule 3: slot 18 waits for the result of slot 8, at the longest until DL slot 16.
TEST_F(UlOrderTest, WaitsForTheRepetition) {
  grant(3, 8, 0);
  for (int dl = 10; dl < 16; ++dl) EXPECT_EQ(next(dl), std::make_pair(0, 0)) << dl;
  EXPECT_EQ(next(16), std::make_pair(18, 2));
  entity.on_pusch(0, {phy::DetState::Present, false, false});
  EXPECT_EQ(next(13), std::make_pair(18, 5));
}

// The slot numbers wrap after 2.9 hours, and a difference of more than half of that has the other
// sign: a UE without UL for so long must still get its next grant.
TEST_F(UlOrderTest, HoursAfterTheLastGrant) {
  constexpr int kHour = 2 * 3600 * 1000;
  int last = 0;
  for (const int pause : {kHour, 3 * kHour / 2, 2 * kHour, 5 * kHour / 2, 14 * kHour / 5}) {
    grant(last + 3, last + 8, 0);
    entity.release_ul(0);
    const int dl = last + pause;
    const auto found = next_ul_slot(layout, entity, slot(dl), &ue);
    ASSERT_TRUE(found) << pause;
    EXPECT_EQ(found->ul_slot, slot(dl + 8));
    last = dl;
  }
}

// Both decisions of 2.3 in their last slots: 18 from slot 16, 19 from slot 17
TEST_F(UlOrderTest, TwoRepetitionsAtTheLastMoment) {
  grant(6, 8, 0);
  grant(7, 9, 1);
  EXPECT_EQ(next(16), std::make_pair(18, 2));
  grant(16, 18, 2);
  EXPECT_EQ(next(17), std::make_pair(19, 2));
}

// TS 38.214 V17.16.0 Table 6.1.2.1.1-1: 0_0 counts in the list of SIB1, 0_1 in that of the UE.
TEST_F(UlOrderTest, FieldsOfBothFormats) {
  auto found = next_ul_slot(layout, entity, slot(3), &ue);
  ASSERT_TRUE(found);
  EXPECT_EQ(found->field_0_0, 4);  // K2 = 5
  EXPECT_EQ(found->field_0_1, 4);
  const UeL2Config odd = make_test_ue(cell, 1);  // K2 = 8 ... 1
  found = next_ul_slot(layout, entity, slot(3), &odd);
  EXPECT_EQ(found->field_0_0, 4);
  EXPECT_EQ(found->field_0_1, 3);
  const UeL2Config part = make_test_ue(cell, 3);  // K2 = 4 ... 1
  EXPECT_EQ(next_ul_slot(layout, entity, slot(3), &part)->field_0_1, kNoRow);
  EXPECT_EQ(next_ul_slot(layout, entity, slot(4), &part)->field_0_1, 0);
  EXPECT_EQ(next_ul_slot(layout, entity, slot(3), nullptr)->field_0_1, kNoRow);
}

}  // namespace
}  // namespace gstack::ran
