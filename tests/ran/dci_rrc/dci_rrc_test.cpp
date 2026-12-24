#include <OCTET_STRING.h>
#include <gtest/gtest.h>
#include <rrc_BWP-DownlinkDedicated.h>
#include <rrc_BWP-UplinkDedicated.h>
#include <rrc_CSI-MeasConfig.h>
#include <rrc_CellGroupConfig.h>
#include <rrc_ControlResourceSet.h>
#include <rrc_DL-CCCH-Message.h>
#include <rrc_DMRS-DownlinkConfig.h>
#include <rrc_DMRS-UplinkConfig.h>
#include <rrc_PDCCH-Config.h>
#include <rrc_PDSCH-Config.h>
#include <rrc_PUSCH-Config.h>
#include <rrc_PhysicalCellGroupConfig.h>
#include <rrc_RRCSetup-IEs.h>
#include <rrc_RRCSetup.h>
#include <rrc_SearchSpace.h>
#include <rrc_ServingCellConfig.h>
#include <rrc_SetupRelease.h>
#include <rrc_SpCellConfig.h>
#include <rrc_UCI-OnPUSCH.h>
#include <rrc_UplinkConfig.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <new>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "common/asn1/asn1.h"
#include "ran/mac/dci/dci_sizes.h"
#include "ran/rrc/codec/broadcast.h"
#include "ran/rrc/codec/downlink.h"
#include "tests/ran/dci_rrc/dci_audit.h"
#include "tests/ran/rrc_codec/support.h"

// Both ends of the PDCCH: what rrc/codec tells the UE, and what ran-slot sends it.
namespace gstack::ran::test {
namespace {

using rrc::Reconfiguration;
using rrc::test::Change;
using rrc::test::make_test_cell;
using rrc::test::make_test_ue;
using Occasion = Reconfiguration::Occasion;

DciAudit audit_of(const CellConfig& cell) {
  return {rrc::encode_mib(cell).value(), rrc::encode_sib1(cell, {}).value()};
}

UeL2Config ue_with_srs(const CellConfig& cell, bool srs) {
  UeL2Config ue = make_test_ue(cell);
  ue.srs.enabled = srs;
  return ue;
}

// A UE from RRCSetup on; every step sends the message that brings it to the next configuration.
class Session {
 public:
  Session(const CellConfig& cell, bool srs) : audit_(audit_of(cell)), change_(cell) {
    change_.l2_before = change_.l2_after = ue_with_srs(cell, srs);
    audit_.on_setup(rrc::encode_setup(0, cell, change_.l2_after).value());
  }

  testing::AssertionResult agrees() const { return audit_.agrees(change_.cell, change_.l2_after); }

  testing::AssertionResult step(const std::function<void(Change&)>& edit,
                                Occasion occasion = Occasion::Regular) {
    change_.occasion = occasion;
    if (occasion == Occasion::AfterReestablishment) audit_.on_reestablishment();
    if (occasion == Occasion::UlResourcesLost) audit_.on_ul_resources_lost();
    if (occasion == Occasion::KeyRefresh) {
      change_.refresh = rrc::KeyRefresh{
          .c_rnti = 0xF000, .t304_ms = 1000, .key_set_change = false, .next_hop_chaining_count = 0};
    }
    edit(change_);
    const auto message = change_.encode();
    if (!message) return testing::AssertionFailure() << message.error().message;
    audit_.on_reconfiguration(message.value());
    const testing::AssertionResult result = agrees();
    change_.l2_before = change_.l2_after;
    change_.drbs_before = change_.drbs_after;
    change_.refresh.reset();
    return result;
  }

 private:
  DciAudit audit_;
  Change change_;
};

void add_srb2_and_data(Change& change) {
  change.l2_after.channels.push_back(rrc::test::srb(2));
  change.l2_after.channels.push_back(rrc::test::data_channel(1));
  change.drbs_after.push_back(rrc::test::data_drb(1, 1, 1U << 9, true));
  change.l2_after.pdsch.mcs_table = change.l2_after.pusch.mcs_table = McsTable::Qam256;
  change.l2_after.csi.cqi_table = McsTable::Qam256;
}
void add_voice(Change& change) {
  change.l2_after.channels.push_back(rrc::test::voice_channel(2));
  change.drbs_after.push_back(rrc::test::voice_drb(2, 2, 1));
}
void nothing(Change& /*change*/) {}

class DciRrc : public testing::TestWithParam<std::tuple<uint16_t, bool>> {
 protected:
  CellConfig cell() const { return make_test_cell(std::get<0>(GetParam())); }
  bool srs() const { return std::get<1>(GetParam()); }
};
INSTANTIATE_TEST_SUITE_P(Cells, DciRrc,
                         testing::Combine(testing::ValuesIn(rrc::test::kBandwidthsMhz),
                                          testing::Bool()),
                         [](const auto& tested) {
                           return std::to_string(std::get<0>(tested.param)) + "MHz" +
                                  (std::get<1>(tested.param) ? "WithSrs" : "WithoutSrs");
                         });

TEST_P(DciRrc, AgreeFromTheSetupToAnEndedCall) {
  Session ue(cell(), srs());
  EXPECT_TRUE(ue.agrees());
  EXPECT_TRUE(ue.step(add_srb2_and_data));
  EXPECT_TRUE(ue.step(add_voice));
  EXPECT_TRUE(ue.step(nothing, Occasion::KeyRefresh));  // reconfigurationWithSync, t304
  EXPECT_TRUE(ue.step(nothing, Occasion::UlResourcesLost));
  EXPECT_TRUE(ue.step([](Change& change) {
    change.l2_after.channels.pop_back();
    change.drbs_after.pop_back();
  }));
  EXPECT_TRUE(ue.step(nothing, Occasion::AfterReestablishment));
}

TEST_P(DciRrc, AgreeOnEveryParameterThatChangesAWidth) {
  Session ue(cell(), srs());
  const CellConfig of = cell();
  EXPECT_TRUE(ue.step(add_srb2_and_data));
  // Shorter lists than those of SIB1, back to them, and lists of one element: no field at all
  for (const size_t n : {size_t{5}, size_t{4}, size_t{1}, of.pusch_alloc.size()}) {
    SCOPED_TRACE(n);
    EXPECT_TRUE(ue.step([&](Change& change) {
      PuschConfig& pusch = change.l2_after.pusch;
      pusch.alloc = of.pusch_alloc;
      while (pusch.alloc.size() > n) pusch.alloc.pop_back();
      PdschConfig& pdsch = change.l2_after.pdsch;
      pdsch.alloc = of.pdsch_alloc;
      while (pdsch.alloc.size() > n) pdsch.alloc.pop_back();
      auto& timings = change.l2_after.pucch.dl_data_to_ul_ack;
      timings.clear();
      for (uint8_t k1 = 1; k1 <= n; ++k1) timings.push_back(k1);
    }));
  }
  EXPECT_TRUE(ue.step([](Change& change) { change.l2_after.pdsch.dmrs_type = 2; }));
  EXPECT_TRUE(ue.step([](Change& change) { change.l2_after.pusch.dmrs_type = 2; }));
  EXPECT_TRUE(ue.step([](Change& change) {
    change.l2_after.pdsch.dmrs_type = change.l2_after.pusch.dmrs_type = 1;
  }));
  // The SRS and with it DCI 0_1 come and go.
  EXPECT_TRUE(
      ue.step([](Change& change) { change.l2_after.srs.enabled = !change.l2_after.srs.enabled; }));
  EXPECT_TRUE(
      ue.step([](Change& change) { change.l2_after.srs.enabled = !change.l2_after.srs.enabled; }));
}

// --- The audit itself: it has to fail when the two ends differ ----------------------------------

TEST(DciAuditTest, FailsForAnotherConfigurationThanThatOfTheMessages) {
  const CellConfig cell = make_test_cell(20);
  const UeL2Config ue = make_test_ue(cell);
  DciAudit audit = audit_of(cell);
  EXPECT_FALSE(audit.agrees(cell, ue));  // nothing dedicated yet
  audit.on_setup(rrc::encode_setup(0, cell, ue).value());
  EXPECT_TRUE(audit.agrees(cell, ue));
  EXPECT_FALSE(audit.agrees(make_test_cell(40), ue));
  const auto differs = [&](const std::function<void(UeL2Config&)>& edit) {
    UeL2Config other = ue;
    edit(other);
    return !audit.agrees(cell, other);
  };
  EXPECT_TRUE(differs([](UeL2Config& other) { other.pdsch.alloc.pop_back(); }));
  EXPECT_TRUE(differs([](UeL2Config& other) {
    while (other.pusch.alloc.size() > 4) other.pusch.alloc.pop_back();
  }));
  EXPECT_TRUE(differs([](UeL2Config& other) {
    while (other.pucch.dl_data_to_ul_ack.size() > 4) other.pucch.dl_data_to_ul_ack.pop_back();
  }));
  EXPECT_TRUE(differs([](UeL2Config& other) { other.pdsch.dmrs_type = 2; }));
  EXPECT_TRUE(differs([](UeL2Config& other) { other.pusch.dmrs_type = 2; }));
  EXPECT_TRUE(differs([](UeL2Config& other) { other.srs.enabled = false; }));
  EXPECT_TRUE(differs([](UeL2Config& other) { other.pdsch.alloc.clear(); }));
  // The same sizes, but the UE would follow another DCI
  EXPECT_TRUE(differs([](UeL2Config& other) { other.pdsch.mcs_table = McsTable::Qam256; }));
  EXPECT_TRUE(differs([](UeL2Config& other) { other.pusch.mcs_table = McsTable::Qam256; }));
  EXPECT_TRUE(differs([](UeL2Config& other) {
    std::swap(other.pucch.dl_data_to_ul_ack[0], other.pucch.dl_data_to_ul_ack[1]);
  }));
  EXPECT_TRUE(
      differs([](UeL2Config& other) { std::swap(other.pucch.set0[0], other.pucch.set0[1]); }));
  EXPECT_TRUE(differs([](UeL2Config& other) { ++other.pusch.alloc[2].k; }));
  EXPECT_TRUE(differs([](UeL2Config& other) { --other.pdsch.alloc[1].n_symbols; }));
  CellConfig other_cell = cell;
  --other_cell.pusch_alloc[0].n_symbols;
  EXPECT_FALSE(audit.agrees(other_cell, ue));

  audit.on_reestablishment();
  EXPECT_FALSE(audit.agrees(cell, ue));
}

TEST(DciAuditTest, FailsUntilTheSrsResourceIsBack) {
  const CellConfig cell = make_test_cell(20);
  Change change(cell);
  change.l2_before = change.l2_after = ue_with_srs(cell, true);
  DciAudit audit = audit_of(cell);
  audit.on_setup(rrc::encode_setup(0, cell, change.l2_after).value());
  EXPECT_TRUE(audit.agrees(cell, change.l2_after));
  audit.on_ul_resources_lost();
  EXPECT_FALSE(audit.agrees(cell, change.l2_after));
  EXPECT_TRUE(audit.agrees(cell, ue_with_srs(cell, false)));  // DCI 0_1 cannot be used
  change.occasion = Occasion::UlResourcesLost;
  audit.on_reconfiguration(change.encode().value());
  EXPECT_TRUE(audit.agrees(cell, change.l2_after));
}

// An RRCSetup whose CellGroupConfig was changed after rrc/codec had written it
Bytes tampered(const Bytes& setup, const std::function<void(rrc_CellGroupConfig_t&)>& edit) {
  const auto message =
      asn1::decode_uper<rrc_DL_CCCH_Message_t>(setup, asn1::kRejectUnknown).value();
  OCTET_STRING_t& container = message->message.choice.c1->choice.rrcSetup->criticalExtensions.choice
                                  .rrcSetup->masterCellGroup;
  const auto group = asn1::decode_uper<rrc_CellGroupConfig_t>({container.buf, container.size},
                                                              asn1::kRejectUnknown)
                         .value();
  edit(*group);
  Bytes octets(4096);
  octets.resize(asn1::encode_uper(*group, octets).value());
  if (OCTET_STRING_fromBuf(&container, reinterpret_cast<const char*>(octets.data()),
                           static_cast<int>(octets.size())) != 0) {
    throw std::bad_alloc();
  }
  Bytes out(4096);
  out.resize(asn1::encode_uper(*message, out).value());
  return out;
}

struct Parts {
  explicit Parts(rrc_CellGroupConfig_t& of)
      : group(of),
        cell(*of.spCellConfig->spCellConfigDedicated),
        pdcch(*cell.initialDownlinkBWP->pdcch_Config->choice.setup),
        pdsch(*cell.initialDownlinkBWP->pdsch_Config->choice.setup),
        pusch(*cell.uplinkConfig->initialUplinkBWP->pusch_Config->choice.setup) {}
  rrc_CellGroupConfig_t& group;
  rrc_ServingCellConfig_t& cell;
  rrc_PDCCH_Config_t& pdcch;
  rrc_PDSCH_Config_t& pdsch;
  rrc_PUSCH_Config_t& pusch;
};

void set(long*& field, long value) { asn1::emplace(field) = value; }

TEST(DciAuditTest, FailsForEveryParameterThatTheGnbMustNotConfigure) {
  const CellConfig cell = make_test_cell(40);
  const UeL2Config ue = make_test_ue(cell);
  const Bytes setup = rrc::encode_setup(0, cell, ue).value();
  const DciSizes sizes = dci_sizes(cell, ue).value();
  const auto size_with = [](const char* format, int bits, int more) {
    return std::string(format) + ", size: " + std::to_string(bits + more) + ' ';
  };
  const auto size_0_1 = [&](int more) {
    return size_with("0_1", sizes.dci_0_1.payload_bits, more);
  };
  const auto size_1_1 = [&](int more) {
    return size_with("1_1", sizes.dci_1_1.payload_bits, more);
  };

  struct Case {
    std::string name;  // in the text of the failure
    std::function<void(Parts&)> edit;
  };
  const std::vector<Case> cases = {
      {size_1_1(3),
       [](Parts& p) {  // tci-PresentInDCI: 3 bits
         set(p.pdcch.controlResourceSetToAddModList->list.array[0]->tci_PresentInDCI, 0);
       }},
      {"fallback DCIs in a UE-specific",
       [](Parts& p) {
         p.pdcch.searchSpacesToAddModList->list.array[0]
             ->searchSpaceType->choice.ue_Specific->dci_Formats =
             rrc_SearchSpace__searchSpaceType__ue_Specific__dci_Formats_formats0_0_And_1_0;
       }},
      {size_1_1(1), [](Parts& p) { set(p.pdsch.vrb_ToPRB_Interleaver, 0); }},
      {"resourceAllocation is not",
       [](Parts& p) {
         p.pdsch.resourceAllocation = rrc_PDSCH_Config__resourceAllocation_dynamicSwitch;
       }},
      {"resourceAllocation is not",
       [](Parts& p) {
         p.pusch.resourceAllocation = rrc_PUSCH_Config__resourceAllocation_resourceAllocationType0;
       }},
      {"maxNrofCodeWordsScheduledByDCI",
       [](Parts& p) {
         set(p.pdsch.maxNrofCodeWordsScheduledByDCI,
             rrc_PDSCH_Config__maxNrofCodeWordsScheduledByDCI_n2);
       }},
      {"MappingTypeA/setup/maxLength",
       [](Parts& p) {
         set(p.pdsch.dmrs_DownlinkForPDSCH_MappingTypeA->choice.setup->maxLength, 0);
       }},
      {"dmrs-DownlinkForPDSCH-MappingTypeB",
       [](Parts& p) {
         auto& dmrs = asn1::emplace(p.pdsch.dmrs_DownlinkForPDSCH_MappingTypeB);
         asn1::choose(dmrs, rrc_SetupRelease_DMRS_DownlinkConfig_PR_setup, dmrs.choice.setup);
       }},
      {"dmrs-UplinkForPUSCH-MappingTypeB",
       [](Parts& p) {
         auto& dmrs = asn1::emplace(p.pusch.dmrs_UplinkForPUSCH_MappingTypeB);
         asn1::choose(dmrs, rrc_SetupRelease_DMRS_UplinkConfig_PR_setup, dmrs.choice.setup);
       }},
      {size_0_1(1),
       [](Parts& p) {
         set(p.pusch.frequencyHopping, rrc_PUSCH_Config__frequencyHopping_intraSlot);
       }},
      {"transformPrecoder is not",
       [](Parts& p) {
         set(p.pusch.transformPrecoder, rrc_PUSCH_Config__transformPrecoder_enabled);
       }},
      {"txConfig is not",
       [](Parts& p) { *p.pusch.txConfig = rrc_PUSCH_Config__txConfig_nonCodebook; }},
      {size_0_1(2),
       [](Parts& p) {  // reportTriggerSize
         set(p.cell.csi_MeasConfig->choice.setup->reportTriggerSize, 2);
       }},
      {size_1_1(-2),  // the DAI
       [](Parts& p) {
         p.group.physicalCellGroupConfig->pdsch_HARQ_ACK_Codebook =
             rrc_PhysicalCellGroupConfig__pdsch_HARQ_ACK_Codebook_semiStatic;
       }},
      {"priorityIndicatorDCI-1-1-r16",
       [](Parts& p) { set(asn1::emplace(p.pdsch.ext1).priorityIndicatorDCI_1_1_r16, 0); }},
      {"priorityIndicatorDCI-0-1-r16",
       [](Parts& p) { set(asn1::emplace(p.pusch.ext1).priorityIndicatorDCI_0_1_r16, 0); }},
      {"harq-ProcessNumberSizeDCI-0-1-r17",
       [](Parts& p) { set(asn1::emplace(p.pusch.ext2).harq_ProcessNumberSizeDCI_0_1_r17, 5); }},
  };
  EXPECT_TRUE([&] {
    DciAudit audit = audit_of(cell);
    audit.on_setup(tampered(setup, [](rrc_CellGroupConfig_t&) {}));
    return audit.agrees(cell, ue);
  }());
  for (const Case& tested : cases) {
    SCOPED_TRACE(tested.name);
    DciAudit audit = audit_of(cell);
    audit.on_setup(tampered(setup, [&](rrc_CellGroupConfig_t& group) {
      Parts parts(group);
      tested.edit(parts);
    }));
    const testing::AssertionResult result = audit.agrees(cell, ue);
    ASSERT_FALSE(result);
    EXPECT_NE(std::string(result.message()).find(tested.name), std::string::npos)
        << result.message();
  }
}

}  // namespace
}  // namespace gstack::ran::test
