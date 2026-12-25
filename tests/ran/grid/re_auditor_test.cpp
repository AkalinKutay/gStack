#include "tests/ran/grid/re_auditor.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

#include "tests/ran/grid/test_cell.h"

// The auditor must see what is wrong, or its silence in the other tests means nothing.
namespace gstack::ran::test {
namespace {

using Prbs = std::vector<uint32_t>;

constexpr SlotPoint kPlain{0, 0, 2}, kSsbSlot{0, 0, 0}, kTrsSlot{0, 0, 11}, kUl{0, 0, 8};

phy::DlSlotRequest dl_request(SlotPoint slot) {
  phy::DlSlotRequest request{};
  request.dl_tti.slot = request.ul_dci.slot = request.tx_data.slot = slot;
  if (slot == kSsbSlot) request.dl_tti.ssb.push_back({});
  return request;
}

phy::PdschPdu pdsch(uint16_t start, uint16_t n_rb) {
  phy::PdschPdu pdu{};
  pdu.bwp_size = 106;
  pdu.dmrs_symbol_mask = 0b1000'0000'0100;
  pdu.freq.type = phy::kFreqAllocRange;
  pdu.freq.start_vrb = start;
  pdu.freq.n_vrb = n_rb;
  pdu.start_symbol = 1;
  pdu.n_symbols = 13;
  return pdu;
}

// All REs with CSI-RS in kTrsSlot: TRS in symbols 4 and 8, CQI and CSI-IM in symbol 12
void reserve_csi_rs(phy::PdschPdu& pdu) {
  pdu.reserved.push_back(
      {.start_crb = 0, .n_rb = 106, .symbol_mask = 1U << 4 | 1U << 8, .re_mask = 0x111});
  pdu.reserved.push_back({.start_crb = 0, .n_rb = 106, .symbol_mask = 1U << 12, .re_mask = 0xF1});
}

phy::PucchPdu pucch(uint16_t rnti, uint8_t format, uint16_t first, uint16_t second, uint8_t symbol,
                    uint8_t shift, uint16_t harq_bits) {
  phy::PucchPdu pdu{};
  pdu.rnti = rnti;
  pdu.format = format;
  pdu.start_prb = first;
  pdu.second_hop_prb = second;
  pdu.n_rb = 1;
  pdu.start_symbol = symbol;
  pdu.n_symbols = 2;
  pdu.freq_hopping = true;
  pdu.initial_cyclic_shift = shift;
  pdu.harq_bits = harq_bits;
  pdu.sr_bits = harq_bits == 0 ? 1 : 0;
  return pdu;
}

phy::PuschPdu pusch(uint16_t rnti, uint16_t start, uint16_t n_rb) {
  phy::PuschPdu pdu{};
  pdu.rnti = rnti;
  pdu.freq.type = phy::kFreqAllocRange;
  pdu.freq.start_vrb = start;
  pdu.freq.n_vrb = n_rb;
  pdu.n_symbols = 14;
  return pdu;
}

class ReAuditorTest : public testing::Test {
 protected:
  CellConfig cell = make_test_cell({});
  ReAuditor auditor{cell};

  bool finds(const std::string& text) const {
    for (const std::string& finding : auditor.findings()) {
      if (finding.find(text) != std::string::npos) return true;
    }
    return false;
  }
};

TEST_F(ReAuditorTest, TwoPdschsSideBySide) {
  phy::DlSlotRequest request = dl_request(kPlain);
  request.dl_tti.pdsch.push_back(pdsch(0, 10));
  request.dl_tti.pdsch.push_back(pdsch(10, 10));
  auditor.check(request);
  EXPECT_EQ(auditor.count(), 0U);
}

TEST_F(ReAuditorTest, TwoPdschsOnOneRb) {
  phy::DlSlotRequest request = dl_request(kPlain);
  request.dl_tti.pdsch.push_back(pdsch(0, 10));
  request.dl_tti.pdsch.push_back(pdsch(9, 10));
  auditor.check(request);
  EXPECT_EQ(auditor.count(), 13U * 12);
  EXPECT_TRUE(finds("PDSCH 1 on PDSCH 0"));
}

// 40 MHz, k_SSB = 12: the SSB starts in the middle of CRB 43 and ends in the middle of CRB 63.
TEST_F(ReAuditorTest, RbsThatTheSsbTouches) {
  for (const auto& [start, n_rb, clean] : {std::tuple<uint16_t, uint16_t, bool>{0, 43, true},
                                           {64, 42, true},
                                           {42, 2, false},
                                           {63, 1, false},
                                           {50, 1, false}}) {
    ReAuditor fresh(cell);
    phy::DlSlotRequest request = dl_request(kSsbSlot);
    request.dl_tti.pdsch.push_back(pdsch(start, n_rb));
    fresh.check(request);
    EXPECT_EQ(fresh.count() == 0, clean) << start;
  }
  // k_SSB = 0: CRB 63 is free
  ReAuditor aligned(make_test_cell({.ssb_on_rb = true}));
  phy::DlSlotRequest request = dl_request(kSsbSlot);
  request.dl_tti.pdsch.push_back(pdsch(63, 43));
  aligned.check(request);
  EXPECT_EQ(aligned.count(), 0U);
}

TEST_F(ReAuditorTest, CsiRsWithoutReservedRes) {
  phy::DlSlotRequest request = dl_request(kTrsSlot);
  request.dl_tti.pdsch.push_back(pdsch(0, 1));
  auditor.check(request);
  // TRS: 3 REs in symbols 4 and 8; CQI and CSI-IM: 1 + 4 REs in symbol 12
  EXPECT_EQ(auditor.count(), 3U + 3 + 1 + 4);
}

TEST_F(ReAuditorTest, DmrsOnCsiRs) {
  phy::DlSlotRequest request = dl_request(kTrsSlot);
  phy::PdschPdu pdu = pdsch(0, 1);
  pdu.dmrs_symbol_mask = 1U << 4;
  reserve_csi_rs(pdu);
  request.dl_tti.pdsch.push_back(pdu);
  auditor.check(request);
  EXPECT_EQ(auditor.count(), 3U);
}

TEST_F(ReAuditorTest, ReservedResWithoutCsiRs) {
  phy::DlSlotRequest request = dl_request(kTrsSlot);
  request.dl_tti.pdsch.push_back(pdsch(0, 2));
  phy::PdschPdu& pdu = request.dl_tti.pdsch[0];
  reserve_csi_rs(pdu);
  auditor.check(request);
  EXPECT_EQ(auditor.count(), 0U);
  // Beside the CSI-RS and in a symbol without them, which here has DMRS; RB 2 is not in the PDSCH.
  pdu.reserved.push_back({.start_crb = 1, .n_rb = 2, .symbol_mask = 1U << 4, .re_mask = 0x003});
  auditor.check(request);
  EXPECT_EQ(auditor.count(), 1U);
  EXPECT_TRUE(finds("PDSCH 0 reserves an RE without CSI-RS, symbol 4, subcarrier 13"));
  pdu.reserved[2].symbol_mask = 1U << 11;
  auditor.check(request);
  EXPECT_EQ(auditor.count(), 1U + 2);
  // The same REs in a slot that has no CSI-RS: 3 in each of two symbols, 5 in one, and those two
  ReAuditor other(cell);
  request.dl_tti.slot = kPlain;
  other.check(request);
  EXPECT_EQ(other.count(), 2U * (3 + 3 + 5) + 2);
}

// The UE does not leave out the CSI-RS there, so that reserving them does not help.
TEST_F(ReAuditorTest, CommonRntisAndCsiRs) {
  const auto count_for = [&](uint16_t rnti, SlotPoint slot) {
    ReAuditor fresh(cell);
    phy::DlSlotRequest request = dl_request(slot);
    phy::PdschPdu pdu = pdsch(0, 10);
    pdu.rnti = rnti;
    if (slot == kTrsSlot) reserve_csi_rs(pdu);
    request.dl_tti.pdsch.push_back(pdu);
    fresh.check(request);
    return fresh.count();
  };
  // SI, P, and the RA-RNTI of the PRACH in slot 19, symbol 9; the lowest and the highest RA-RNTI
  for (const int rnti : {0xFFFF, 0xFFFE, 1 + 9 + 14 * 19, 1, 17920}) {
    EXPECT_EQ(count_for(static_cast<uint16_t>(rnti), kTrsSlot), 1U) << rnti;
    EXPECT_EQ(count_for(static_cast<uint16_t>(rnti), kPlain), 0U) << rnti;
  }
  for (const int rnti : {17921, 0xFFEF}) {  // C-RNTI and TC-RNTI (2.6)
    EXPECT_EQ(count_for(static_cast<uint16_t>(rnti), kTrsSlot), 0U) << rnti;
  }
}

TEST_F(ReAuditorTest, PdschInUlSymbols) {
  phy::DlSlotRequest request = dl_request({0, 0, 7});
  phy::PdschPdu pdu = pdsch(0, 1);
  pdu.n_symbols = 5;
  request.dl_tti.pdsch.push_back(pdu);
  auditor.check(request);
  EXPECT_EQ(auditor.count(), 0U);
  request.dl_tti.pdsch[0].n_symbols = 6;
  auditor.check(request);
  EXPECT_EQ(auditor.count(), 1U);
}

TEST_F(ReAuditorTest, PdcchOfBothCoresets) {
  // CORESET 0 of 48 RBs from RB 27 on; N_ID = 1: CCE 0 is bundle f(0) = 1, RBs 33-38.
  phy::PdcchPdu common{};
  common.bwp_start_crb = 27;
  common.bwp_size = 48;
  common.n_symbols = 1;
  common.cce_reg_mapping = phy::kCceRegInterleaved;
  common.reg_bundle_size = 6;
  common.interleaver_size = 2;
  common.shift_index = 1;
  common.coreset_type = phy::kCoreset0;
  phy::DciPdu dci{};
  dci.aggregation_level = 1;
  EXPECT_EQ(ReAuditor::pdcch_crbs(common, dci), (Prbs{33, 34, 35, 36, 37, 38}));
  // CCE 1: r = 1, c = 0: f = C + n_shift = 5, RBs 57-62
  dci.cce_index = 1;
  EXPECT_EQ(ReAuditor::pdcch_crbs(common, dci).front(), 57U);

  phy::PdcchPdu dedicated{};
  dedicated.bwp_size = 106;
  dedicated.n_symbols = 1;
  dedicated.freq_domain_bitmap = 0b101ULL << 42;  // groups 0 and 2
  dedicated.coreset_type = phy::kCoresetOther;
  EXPECT_EQ(ReAuditor::pdcch_crbs(dedicated, dci), (Prbs{12, 13, 14, 15, 16, 17}));

  dedicated.freq_domain_bitmap = ((uint64_t{1} << 17) - 1) << 28;
  phy::DlSlotRequest request = dl_request(kPlain);
  dci.cce_index = 0;
  common.dci.push_back(dci);
  dci.cce_index = 6;  // RBs 36-41
  dedicated.dci.push_back(dci);
  request.dl_tti.pdcch.push_back(common);
  request.ul_dci.pdcch.push_back(dedicated);
  auditor.check(request);
  EXPECT_EQ(auditor.count(), 3U * 12);  // RBs 36, 37, 38
}

// TS 38.211 V17.11.0 7.3.1.6 by hand
TEST_F(ReAuditorTest, InterleavedVrbs) {
  phy::PdschPdu pdu = pdsch(0, 6);
  pdu.vrb_interleaved = true;
  pdu.coreset_start_prb = 27;
  pdu.n_bwp_init_rb = 48;
  // Type 0: 24 bundles of 2 from RB 27 on; f(0) = 0, f(1) = 12, f(2) = 1
  pdu.vrb_context = phy::kVrbType0Css;
  EXPECT_EQ(auditor.pdsch_prbs(pdu), (Prbs{27, 28, 51, 52, 29, 30}));
  // Other common search spaces: bundles start at even CRBs. 27 is odd, so the first one has one RB
  // and there are 25: C = 12, f(1) = 12, f(2) = 1; bundle 12 is RB 27 + 23, + 24.
  pdu.vrb_context = phy::kVrbCss;
  EXPECT_EQ(auditor.pdsch_prbs(pdu), (Prbs{27, 50, 51, 28, 29, 52}));
  // The last VRB is in the last bundle, which stays where it is.
  pdu.freq.start_vrb = 47;
  pdu.freq.n_vrb = 1;
  EXPECT_EQ(auditor.pdsch_prbs(pdu), Prbs{74});
}

TEST_F(ReAuditorTest, CyclicShiftsOfFormat0) {
  phy::UlTtiRequest request{};
  request.slot = kUl;
  // SR on shifts 0, 4 and 8, and one bit each on 0/6, 4/10, 8/2 in the common set
  for (const uint8_t shift : {uint8_t{0}, uint8_t{4}, uint8_t{8}}) {
    request.pucch.push_back(pucch(static_cast<uint16_t>(100 + shift), 0, 0, 105, 0, shift, 0));
    request.pucch.push_back(pucch(static_cast<uint16_t>(200 + shift), 0, 0, 105, 12, shift, 1));
  }
  auditor.check(request);
  EXPECT_EQ(auditor.count(), 0U);
  request.pucch.push_back(pucch(300, 0, 0, 105, 0, 6, 1));  // 6 and 0
  auditor.check(request);
  EXPECT_EQ(auditor.count(), 2U);  // both hops
  EXPECT_TRUE(finds("cyclic shift in use"));
}

TEST_F(ReAuditorTest, Format2OnFormat0) {
  phy::UlTtiRequest request{};
  request.slot = kUl;
  request.pucch.push_back(pucch(1, 0, 2, 103, 4, 0, 1));
  request.pucch.push_back(pucch(2, 2, 2, 100, 4, 0, 4));
  auditor.check(request);
  EXPECT_EQ(auditor.count(), 12U);
}

TEST_F(ReAuditorTest, PuschInTheBand) {
  phy::UlTtiRequest request{};
  request.slot = kUl;
  request.pusch.push_back(pusch(1, 0, 106));
  auditor.check(request);
  EXPECT_EQ(auditor.count(), 0U);
  request.pucch.push_back(pucch(2, 0, 1, 104, 0, 0, 1));
  auditor.check(request);
  EXPECT_EQ(auditor.count(), 2U * 12 + 1);
  // Not on the same RE, but the band belongs to PUCCH then (2.13).
  ReAuditor other(cell);
  request.pusch[0] = pusch(1, 3, 90);
  other.check(request);
  EXPECT_EQ(other.count(), 1U);
}

TEST_F(ReAuditorTest, OneTransmissionForEachUe) {
  phy::UlTtiRequest request{};
  request.slot = kUl;
  request.pusch.push_back(pusch(1, 20, 5));
  request.pucch.push_back(pucch(1, 0, 1, 104, 0, 0, 1));
  auditor.check(request);
  EXPECT_TRUE(finds("sends more than once"));
}

TEST_F(ReAuditorTest, PrachAndPusch) {
  phy::UlTtiRequest request{};
  request.slot = {0, 0, 19};
  request.prach.push_back(
      {.format = phy::kPrachFormatA2, .start_symbol = 9, .n_occasions_time = 1, .fd_occasion = 0});
  request.pusch.push_back(pusch(1, 16, 90));
  auditor.check(request);
  EXPECT_EQ(auditor.count(), 0U);
  request.pusch[0] = pusch(1, 15, 1);
  auditor.check(request);
  EXPECT_EQ(auditor.count(), 4U * 9 + 1);  // subcarriers 2-140 of 144: 9 in the last RB
}

}  // namespace
}  // namespace gstack::ran::test
