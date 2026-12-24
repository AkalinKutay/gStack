#include "tests/ran/dci_rrc/dci_audit.h"

#include <rrc_BCCH-BCH-Message.h>
#include <rrc_BCCH-DL-SCH-Message.h>
#include <rrc_CellGroupConfig.h>
#include <rrc_DL-CCCH-Message.h>
#include <rrc_DL-DCCH-Message.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <numeric>
#include <stdexcept>
#include <utility>

#include "ran/mac/dci/dci.h"

namespace gstack::ran::test {
namespace {

// The RRC parameters that TS 38.212 V17.13.0 names in 7.3.1.0, 7.3.1.1.1, 7.3.1.1.2, 7.3.1.2.1 and
// 7.3.1.2.2, without the suffix of the release. A few have another name in TS 38.331 than there.
constexpr std::array kNamed = std::to_array<std::string_view>({
    // Cells, carriers and BWPs
    "crossCarrierSchedulingConfig",
    "downlinkBWP-ToAddModList",
    "firstActiveDownlinkBWP-Id",
    "firstActiveUplinkBWP-Id",
    "firstOutsideActiveTimeBWP-Id",
    "firstWithinActiveTimeBWP-Id",
    "sCellToAddModList",
    "secondaryCellGroup",
    "spCellConfigCommon",
    "supplementaryUplink",
    "uplinkBWP-ToAddModList",
    // RNTIs of other formats, configured grants, sidelink, unlicensed spectrum
    "cg-RetransmissionTimer",
    "channelAccessMode",
    "channelAccessMode2",
    "configuredGrantConfig",
    "cs-RNTI",
    "mcs-C-RNTI",
    "msgB-ResponseWindow",
    "ra-PreambleIndex",
    "ra-ResponseWindow",
    "semiStaticChannelAccessConfigUE",
    "sl-CS-RNTI",
    "sl-RNTI",
    "sp-CSI-RNTI",
    "trs-ResourceSetConfig",
    "ul-AccessConfigListDCI-0-1",
    "ul-AccessConfigListDCI-1-1",
    "useInterlacePUCCH-PUSCH",
    // Search spaces and CORESETs
    "controlResourceSetToAddModListSizeExt",
    "coresetPoolIndex",
    "dci-Format2-0",
    "dci-Format2-1",
    "dci-Format2-2",
    "dci-Format2-3",
    "dci-Formats",
    "dci-Formats-MT",
    "dci-FormatsExt",
    "dci-FormatsSL",
    "pdcch-SkippingDurationList",
    "searchSpaceGroupIdList",
    "searchSpaceType",
    "searchSpacesToAddModListExt",
    "tci-PresentInDCI",
    // PDSCH
    "aperiodic-ZP-CSI-RS-ResourceSetsToAddModList",
    "codeBlockGroupFlushIndicator",
    "codeBlockGroupTransmission",
    "dmrs-DownlinkForPDSCH-MappingTypeA",
    "dmrs-DownlinkForPDSCH-MappingTypeB",
    "dmrs-Type",
    "harq-ProcessNumberSizeDCI-1-1",
    "maxCodeBlockGroupsPerTransportBlock",
    "maxLength",
    "maxMIMO-Layers",
    "maxNrofCodeWordsScheduledByDCI",
    "minimumSchedulingOffsetK0",
    "pdsch-Config",
    "pdsch-TimeDomainAllocationList",
    "pdsch-TimeDomainAllocationListForMultiPDSCH",
    "prb-BundlingType",
    "priorityIndicatorDCI-1-1",
    "rateMatchPatternGroup1",
    "rateMatchPatternGroup2",
    "resourceAllocation",
    "secondTPCFieldDCI-1-1",
    "vrb-ToPRB-Interleaver",
    // HARQ-ACK and PUCCH
    "ackNackFeedbackMode",
    "dl-DataToUL-ACK",
    "dormancyGroupWithinActiveTime",
    "fdmed-ReceptionMulticast",
    "nfi-TotalDAI-Included",
    "nrofHARQ-Processes",
    "pdsch-HARQ-ACK-Codebook",
    "pdsch-HARQ-ACK-Codebook-secondaryPUCCHgroup",
    "pdsch-HARQ-ACK-CodebookList",
    "pdsch-HARQ-ACK-CodebookListMulticast",
    "pdsch-HARQ-ACK-EnhType3DCI-Field",
    "pdsch-HARQ-ACK-EnhType3DCI-FieldSecondaryPUCCHgroup",
    "pdsch-HARQ-ACK-EnhType3SecondaryToAddModList",
    "pdsch-HARQ-ACK-EnhType3ToAddModList",
    "pdsch-HARQ-ACK-OneShotFeedback",
    "pdsch-HARQ-ACK-Retx",
    "pdsch-HARQ-ACK-RetxSecondaryPUCCHgroup",
    "pucch-Config",
    "pucch-sSCellDyn",
    "pucch-sSCellDynSecondaryPUCCHgroup",
    "ul-TotalDAI-Included",
    // PUSCH, SRS and CSI
    "availableSlotOffsetList",
    "betaOffsets",
    "codebookSubset",
    "dmrs-UplinkForPUSCH-MappingTypeA",
    "dmrs-UplinkForPUSCH-MappingTypeB",
    "dmrs-UplinkTransformPrecoding",
    "frequencyHopping",
    "frequencyHoppingDCI-0-1",
    "frequencyHoppingOffsetLists",
    "harq-ProcessNumberSizeDCI-0-1",
    "invalidSymbolPatternIndicatorDCI-0-1",
    "maxRank",
    "minimumSchedulingOffsetK2",
    "msg3-transformPrecoder",
    "olpc-ParameterSetDCI-0-1",
    "p0-PUSCH-SetList",
    "phaseTrackingRS",
    "priorityIndicatorDCI-0-1",
    "pusch-Config",
    "pusch-RepTypeIndicatorDCI-0-1",
    "pusch-ServingCellConfig",
    "pusch-TimeDomainAllocationList",
    "pusch-TimeDomainAllocationListDCI-0-1",
    "pusch-TimeDomainAllocationListForMultiPUSCH",
    "reportTriggerSize",
    "secondTPCFieldDCI-0-1",
    "srs-Config",
    "srs-ResourceSetToAddModList",
    "tp-pi2BPSK",
    "transformPrecoder",
    "txConfig",
    "uci-OnPUSCH-ListDCI-0-1",
    "ul-FullPowerTransmission",
    "usage",
});

// "pdsch-HARQ-ACK-Codebook-r16" -> "pdsch-HARQ-ACK-Codebook"
std::string_view without_release(std::string_view name) {
  const size_t dash = name.rfind('-');
  if (dash == std::string_view::npos || dash + 2 >= name.size()) return name;
  const std::string_view suffix = name.substr(dash + 1);
  const bool release = (suffix[0] == 'r' || suffix[0] == 'v') &&
                       std::isdigit(static_cast<unsigned char>(suffix[1])) != 0;
  return release ? name.substr(0, dash) : name;
}

const Node& there(const Node& parent, std::string_view path) {
  const Node* const node = parent.find(path);
  if (node == nullptr) throw std::runtime_error(std::string(path) + ": absent");
  return *node;
}

int log2_ceil(size_t n) {
  int bits = 0;
  while ((size_t{1} << bits) < n) ++bits;
  return bits;
}
int riv_bits(int n_rb) {
  const auto n = static_cast<size_t>(n_rb);
  return log2_ceil(n * (n + 1) / 2);
}

// TS 38.214 V17.16.0 5.1.2.2.2, for n RBs
int riv_of(int n, int start, int length) {
  return length - 1 <= n / 2 ? n * (length - 1) + start : n * (n - length + 1) + (n - 1 - start);
}

// What an absent k0 and k2 mean with 30 kHz, TS 38.331 V17.18.0 6.3.2
constexpr long kNoK0 = 0, kNoK2 = 1;

std::vector<long> numbers(const Node& list) {
  std::vector<long> values;
  values.reserve(list.children.size());
  for (const Node& element : list.children) values.push_back(element.number);
  return values;
}

}  // namespace

// === Reading ==================================================================================

void DciAudit::expect(const Node& parent, std::string_view path, std::string_view word) {
  const Node* const node = parent.find(path);
  if (node == nullptr || node->word != word) {
    problems_.push_back(std::string(path) + " is not " + std::string(word));
  }
}

void DciAudit::report_unread(const Node& node, const std::string& path) {
  for (const Node& child : node.children) {
    const std::string place = path.empty() ? child.name : path + '/' + child.name;
    const bool named =
        std::find(kNamed.begin(), kNamed.end(), without_release(child.name)) != kNamed.end();
    if (named && !child.read) {
      problems_.push_back(place + ": TS 38.212 7.3.1 names it, and nobody expects it");
    }
    report_unread(child, place);
  }
}

// locationAndBandwidth: an RIV for 275 RBs, TS 38.213 V17.14.0 12. Returns the number of RBs.
int DciAudit::read_bwp(const Node& bwp) {
  constexpr int kN = 275;
  const long riv = there(bwp, "genericParameters/locationAndBandwidth").number;
  for (int length = 1; length <= kN; ++length) {
    for (int start = 0; start + length <= kN; ++start) {
      if (riv_of(kN, start, length) != riv) continue;
      if (start != 0) problems_.emplace_back("an initial BWP that starts above the carrier");
      return length;
    }
  }
  throw std::runtime_error("locationAndBandwidth");
}

DciAudit::Allocs DciAudit::read_allocs(const Node& list, std::string_view slot_offset,
                                       long absent) {
  Allocs allocs;
  for (const Node& item : list.children) {
    expect(item, "mappingType", "typeA");
    // SLIV, TS 38.214 V17.16.0 5.1.2.1 and 6.1.2.1
    const long sliv = there(item, "startSymbolAndLength").number;
    long length = sliv / 14 + 1, start = sliv % 14;
    if (start + length > 14) {
      length = 16 - length;
      start = 13 - start;
    }
    const Node* const offset = item.find(slot_offset);
    allocs.push_back({offset != nullptr ? offset->number : absent, start, length});
  }
  return allocs;
}

DciAudit::DciAudit(uint32_t mib, std::span<const uint8_t> sib1) {
  const std::array octets = {static_cast<uint8_t>(mib >> 16), static_cast<uint8_t>(mib >> 8),
                             static_cast<uint8_t>(mib)};
  const Node message = decode_tree<rrc_BCCH_BCH_Message_t>(octets);
  expect(message, "message/mib/subCarrierSpacingCommon", "scs30or120");
  // TS 38.213 V17.14.0 Table 13-4, SSB and PDCCH with 30 kHz
  const long index = there(message, "message/mib/pdcch-ConfigSIB1/controlResourceSetZero").number;
  coreset0_n_rb_ = index <= 9 ? 24 : 48;
  read_sib1(decode_tree<rrc_BCCH_DL_SCH_Message_t>(sib1));
}

void DciAudit::read_sib1(const Node& message) {
  const Node& cell =
      there(message, "message/c1/systemInformationBlockType1/servingCellConfigCommon");
  const Node& downlink = there(cell, "downlinkConfigCommon/initialDownlinkBWP");
  dl_bwp_n_rb_ = read_bwp(downlink);
  common_dl_allocs_ = read_allocs(
      there(downlink, "pdsch-ConfigCommon/setup/pdsch-TimeDomainAllocationList"), "k0", kNoK0);
  const Node& spaces = there(downlink, "pdcch-ConfigCommon/setup/commonSearchSpaceList");
  for (const Node& space : spaces.children) read_search_space(space, common_spaces_);

  const Node& uplink = there(cell, "uplinkConfigCommon/initialUplinkBWP");
  ul_bwp_n_rb_ = read_bwp(uplink);
  common_ul_allocs_ = read_allocs(
      there(uplink, "pusch-ConfigCommon/setup/pusch-TimeDomainAllocationList"), "k2", kNoK2);
  // The LSBs of the SFN in the DCI for a RAR exist only in unlicensed spectrum.
  uplink.find("rach-ConfigCommon/setup/rach-ConfigGeneric/ra-ResponseWindow");
  report_unread(message, "SIB1");
}

void DciAudit::on_setup(std::span<const uint8_t> dl_ccch) {
  dedicated_ = {};
  const Node message = decode_tree<rrc_DL_CCCH_Message_t>(dl_ccch);
  const Node& setup = there(message, "message/c1/rrcSetup/criticalExtensions/rrcSetup");
  read_cell_group(there(setup, "masterCellGroup"));
  report_unread(message, "RRCSetup");
}

void DciAudit::on_reconfiguration(std::span<const uint8_t> dl_dcch) {
  const Node message = decode_tree<rrc_DL_DCCH_Message_t>(dl_dcch);
  const Node& body =
      there(message, "message/c1/rrcReconfiguration/criticalExtensions/rrcReconfiguration");
  if (body.find("nonCriticalExtension/fullConfig") != nullptr) dedicated_ = {};
  const Node* const group = body.find("nonCriticalExtension/masterCellGroup");
  if (group != nullptr) read_cell_group(*group);
  report_unread(message, "RRCReconfiguration");
}

void DciAudit::read_cell_group(const Node& container) {
  const Node group = decode_tree<rrc_CellGroupConfig_t>(container.octets);
  if (const Node* const l1 = group.find("physicalCellGroupConfig"); l1 != nullptr) {
    dedicated_.harq_codebook = there(*l1, "pdsch-HARQ-ACK-Codebook").word;
  }
  if (group.find("spCellConfig/reconfigurationWithSync") != nullptr) {
    // The reset of MAC ends the timeAlignmentTimer (TS 38.321 V17.15.0 5.12, 5.2), upon which the
    // UE releases the SRS resources, but not the sets (TS 38.331 V17.18.0 5.3.12).
    dedicated_.srs_resources.clear();
  }
  if (const Node* const cell = group.find("spCellConfig/spCellConfigDedicated"); cell != nullptr) {
    read_serving_cell(*cell);
  }
  report_unread(group, "CellGroupConfig");
}

void DciAudit::read_serving_cell(const Node& cell) {
  const auto read = [&](std::string_view path, void (DciAudit::*function)(const Node&)) {
    if (const Node* const node = cell.find(path); node != nullptr) (this->*function)(*node);
  };
  for (const std::string_view path :
       {"firstActiveDownlinkBWP-Id", "uplinkConfig/firstActiveUplinkBWP-Id"}) {
    const Node* const bwp = cell.find(path);
    if (bwp != nullptr && bwp->number != 0) {
      problems_.push_back(std::string(path) + " is not the initial BWP");
    }
  }
  read("initialDownlinkBWP/pdcch-Config", &DciAudit::read_pdcch);
  read("initialDownlinkBWP/pdsch-Config", &DciAudit::read_pdsch);
  read("uplinkConfig/initialUplinkBWP/pucch-Config", &DciAudit::read_pucch);
  read("uplinkConfig/initialUplinkBWP/pusch-Config", &DciAudit::read_pusch);
  read("uplinkConfig/initialUplinkBWP/srs-Config", &DciAudit::read_srs);
  read("csi-MeasConfig", &DciAudit::read_csi);
  // 7.3.1.1.2 means the one of PUSCH-ServingCellConfig.
  cell.find("pdsch-ServingCellConfig/setup/maxMIMO-Layers");
}

// The remarks on absent fields below are the need codes of TS 38.331 V17.18.0 6.3.2.

void DciAudit::read_pdcch(const Node& config) {
  if (config.find("release") != nullptr) {
    dedicated_.tci_present.clear();
    dedicated_.spaces.clear();
    return;
  }
  const Node& setup = there(config, "setup");
  if (const Node* const list = setup.find("controlResourceSetToReleaseList"); list != nullptr) {
    for (const Node& id : list->children) dedicated_.tci_present.erase(id.number);
  }
  if (const Node* const list = setup.find("controlResourceSetToAddModList"); list != nullptr) {
    for (const Node& coreset : list->children) {
      dedicated_.tci_present[there(coreset, "controlResourceSetId").number] =
          coreset.find("tci-PresentInDCI") != nullptr;  // Need S
    }
  }
  if (const Node* const list = setup.find("searchSpacesToReleaseList"); list != nullptr) {
    for (const Node& id : list->children) dedicated_.spaces.erase(id.number);
  }
  if (const Node* const list = setup.find("searchSpacesToAddModList"); list != nullptr) {
    for (const Node& space : list->children) read_search_space(space, dedicated_.spaces);
  }
}

void DciAudit::read_search_space(const Node& space, std::map<long, SearchSpace>& spaces) {
  SearchSpace& known = spaces[there(space, "searchSpaceId").number];
  if (const Node* const coreset = space.find("controlResourceSetId"); coreset != nullptr) {
    known.coreset = coreset->number;
  }
  const Node* const type = space.find("searchSpaceType");
  if (type == nullptr) return;  // Need M
  const Node* const formats = type->find("ue-Specific/dci-Formats");
  known.ue_specific = formats != nullptr;
  known.fallback = known.ue_specific ? formats->word == "formats0-0-And-1-0"
                                     : type->find("common/dci-Format0-0-AndFormat1-0") != nullptr;
}

void DciAudit::read_pdsch(const Node& config) {
  if (config.find("release") != nullptr) {
    dedicated_.pdsch.reset();
    return;
  }
  const Node& setup = there(config, "setup");
  if (!dedicated_.pdsch) dedicated_.pdsch.emplace();
  Pdsch& pdsch = *dedicated_.pdsch;
  expect(setup, "resourceAllocation", "resourceAllocationType1");
  pdsch.vrb_interleaver = setup.find("vrb-ToPRB-Interleaver") != nullptr;  // Need S
  pdsch.dynamic_bundling = setup.find("prb-BundlingType/dynamicBundling") != nullptr;
  const Node* const mcs_table = setup.find("mcs-Table");  // Need S
  pdsch.mcs_table = mcs_table != nullptr ? mcs_table->word : "";
  if (const Node* const list = setup.find("pdsch-TimeDomainAllocationList"); list != nullptr) {
    pdsch.allocs.reset();  // Need M
    if (const Node* const allocs = list->find("setup"); allocs != nullptr) {
      pdsch.allocs = read_allocs(*allocs, "k0", kNoK0);
    }
  }
  if (const Node* const dmrs = setup.find("dmrs-DownlinkForPDSCH-MappingTypeA/setup");
      dmrs != nullptr) {
    pdsch.dmrs_type = dmrs->find("dmrs-Type") != nullptr ? 2 : 1;  // Need S, type2 is its one value
  }
}

void DciAudit::read_pusch(const Node& config) {
  if (config.find("release") != nullptr) {
    dedicated_.pusch.reset();
    return;
  }
  const Node& setup = there(config, "setup");
  if (!dedicated_.pusch) dedicated_.pusch.emplace();
  Pusch& pusch = *dedicated_.pusch;
  expect(setup, "resourceAllocation", "resourceAllocationType1");
  const Node* const scheme = setup.find("txConfig");  // Need S
  pusch.codebook = scheme != nullptr && scheme->word == "codebook";
  if (scheme != nullptr) expect(setup, "txConfig", "codebook");
  // One port has no precoding, whatever these say.
  setup.find("codebookSubset");
  setup.find("maxRank");
  pusch.hopping = setup.find("frequencyHopping") != nullptr;  // Need S
  const Node* const mcs_table = setup.find("mcs-Table");      // Need S
  pusch.mcs_table = mcs_table != nullptr ? mcs_table->word : "";
  if (setup.find("transformPrecoder") != nullptr) {  // Need S: as msg3-transformPrecoder
    expect(setup, "transformPrecoder", "disabled");
  }
  if (const Node* const list = setup.find("pusch-TimeDomainAllocationList"); list != nullptr) {
    pusch.allocs.reset();  // Need M
    if (const Node* const allocs = list->find("setup"); allocs != nullptr) {
      pusch.allocs = read_allocs(*allocs, "k2", kNoK2);
    }
  }
  if (const Node* const dmrs = setup.find("dmrs-UplinkForPUSCH-MappingTypeA/setup");
      dmrs != nullptr) {
    pusch.dmrs_type = dmrs->find("dmrs-Type") != nullptr ? 2 : 1;  // Need S
  }
  if (const Node* const uci = setup.find("uci-OnPUSCH"); uci != nullptr) {
    if (uci->find("release") != nullptr) {
      pusch.semi_static_beta_offsets = false;
    } else if (const Node* const offsets = uci->find("setup/betaOffsets"); offsets != nullptr) {
      pusch.semi_static_beta_offsets = offsets->find("semiStatic") != nullptr;  // Need M
    }
  }
}

void DciAudit::read_pucch(const Node& config) {
  if (config.find("release") != nullptr) {
    dedicated_.harq_timings.clear();
    dedicated_.pucch_sets.clear();
    return;
  }
  const Node& setup = there(config, "setup");
  if (const Node* const timings = setup.find("dl-DataToUL-ACK"); timings != nullptr) {
    dedicated_.harq_timings = numbers(*timings);  // Need M
  }
  if (const Node* const list = setup.find("resourceSetToReleaseList"); list != nullptr) {
    for (const Node& id : list->children) dedicated_.pucch_sets.erase(id.number);
  }
  if (const Node* const list = setup.find("resourceSetToAddModList"); list != nullptr) {
    for (const Node& set : list->children) {
      dedicated_.pucch_sets[there(set, "pucch-ResourceSetId").number] =
          numbers(there(set, "resourceList"));
    }
  }
}

void DciAudit::read_srs(const Node& config) {
  if (config.find("release") != nullptr) {
    dedicated_.srs_sets.clear();
    dedicated_.srs_resources.clear();
    return;
  }
  const Node& setup = there(config, "setup");
  if (const Node* const list = setup.find("srs-ResourceSetToReleaseList"); list != nullptr) {
    for (const Node& id : list->children) dedicated_.srs_sets.erase(id.number);
  }
  if (const Node* const list = setup.find("srs-ResourceSetToAddModList"); list != nullptr) {
    for (const Node& set : list->children) {
      expect(set, "usage", "codebook");
      std::vector<long>& ids = dedicated_.srs_sets[there(set, "srs-ResourceSetId").number];
      if (const Node* const members = set.find("srs-ResourceIdList"); members != nullptr) {
        ids = numbers(*members);
      }
    }
  }
  if (const Node* const list = setup.find("srs-ResourceToReleaseList"); list != nullptr) {
    for (const Node& id : list->children) dedicated_.srs_resources.erase(id.number);
  }
  if (const Node* const list = setup.find("srs-ResourceToAddModList"); list != nullptr) {
    for (const Node& resource : list->children) {
      dedicated_.srs_resources[there(resource, "srs-ResourceId").number] =
          there(resource, "nrofSRS-Ports").word;
    }
  }
}

void DciAudit::read_csi(const Node& config) {
  if (config.find("release") != nullptr) {
    dedicated_.csi_request_bits = 0;
  } else if (const Node* const size = config.find("setup/reportTriggerSize"); size != nullptr) {
    dedicated_.csi_request_bits = static_cast<int>(size->number);  // Need M
  }
}

// === Comparing ================================================================================

size_t DciAudit::n_srs_resources() const {
  size_t n = 0;
  for (const auto& [id, resources] : dedicated_.srs_sets) {
    n += static_cast<size_t>(std::count_if(resources.begin(), resources.end(), [&](long resource) {
      return dedicated_.srs_resources.count(resource) != 0;
    }));
  }
  return n;
}

bool DciAudit::tci_in_dci() const {
  return std::any_of(dedicated_.spaces.begin(), dedicated_.spaces.end(), [&](const auto& entry) {
    const SearchSpace& space = entry.second;
    const auto coreset = dedicated_.tci_present.find(space.coreset);
    return space.ue_specific && coreset != dedicated_.tci_present.end() && coreset->second;
  });
}

DciAudit::Formats DciAudit::formats() const {
  const Pdsch pdsch = dedicated_.pdsch.value_or(Pdsch{});
  const Pusch pusch = dedicated_.pusch.value_or(Pusch{});
  const bool dynamic = dedicated_.harq_codebook == "dynamic";
  const size_t n_srs = n_srs_resources();
  return {
      .dci_0_0 = {{"identifier", 1},
                  {"FDRA", riv_bits(ul_bwp_n_rb_)},
                  {"TDRA", 4},
                  {"frequency hopping flag", 1},
                  {"MCS", 5},
                  {"NDI", 1},
                  {"RV", 2},
                  {"HARQ process", 4},
                  {"TPC", 2}},
      .dci_1_0 = {{"identifier", 1},
                  {"FDRA", riv_bits(coreset0_n_rb_)},
                  {"TDRA", 4},
                  {"VRB-to-PRB mapping", 1},
                  {"MCS", 5},
                  {"NDI", 1},
                  {"RV", 2},
                  {"HARQ process", 4},
                  {"DAI", 2},
                  {"TPC", 2},
                  {"PUCCH resource", 3},
                  {"HARQ timing", 3}},
      .dci_0_1 = {{"identifier", 1},
                  {"FDRA", riv_bits(ul_bwp_n_rb_)},
                  {"TDRA", log2_ceil(pusch.allocs.value_or(common_ul_allocs_).size())},
                  {"frequency hopping flag", pusch.hopping ? 1 : 0},
                  {"MCS", 5},
                  {"NDI", 1},
                  {"RV", 2},
                  {"HARQ process", 4},
                  {"DAI", dynamic ? 2 : 1},
                  {"TPC", 2},
                  // Precoding information follows; it has no bits with one port.
                  {"SRS resource indicator", n_srs > 1 ? log2_ceil(n_srs) : 0},
                  {"antenna ports", pusch.dmrs_type == 2 ? 4 : 3},
                  {"SRS request", 2},
                  {"CSI request", dedicated_.csi_request_bits},
                  {"beta_offset", pusch.semi_static_beta_offsets ? 0 : 2},
                  {"DMRS sequence initialization", 1},
                  {"UL-SCH indicator", 1}},
      .dci_1_1 = {{"identifier", 1},
                  {"FDRA", riv_bits(dl_bwp_n_rb_)},
                  {"TDRA", log2_ceil(pdsch.allocs.value_or(common_dl_allocs_).size())},
                  {"VRB-to-PRB mapping", pdsch.vrb_interleaver ? 1 : 0},
                  {"PRB bundling size", pdsch.dynamic_bundling ? 1 : 0},
                  {"MCS", 5},
                  {"NDI", 1},
                  {"RV", 2},
                  {"HARQ process", 4},
                  {"DAI", dynamic ? 2 : 0},
                  {"TPC", 2},
                  {"PUCCH resource", 3},
                  {"HARQ timing", log2_ceil(dedicated_.harq_timings.size())},
                  {"antenna ports", pdsch.dmrs_type == 2 ? 5 : 4},
                  {"TCI", tci_in_dci() ? 3 : 0},
                  {"SRS request", 2},
                  {"DMRS sequence initialization", 1}},
  };
}

void DciAudit::compare_search_spaces(std::vector<std::string>& faults) const {
  const auto falls_back = [](const auto& entry) {
    return entry.second.fallback && !entry.second.ue_specific;
  };
  // TC-RNTI. A UE with a search space of its own looks for its C-RNTI no longer in the one for
  // random access (TS 38.213 V17.14.0 10.1), so the second needs a Type3-PDCCH one.
  if (std::none_of(common_spaces_.begin(), common_spaces_.end(), falls_back)) {
    faults.emplace_back("no search space of SIB1 for DCI 0_0 and 1_0");
  }
  if (std::none_of(dedicated_.spaces.begin(), dedicated_.spaces.end(), falls_back)) {
    faults.emplace_back("no search space for DCI 0_0 and 1_0 with C-RNTI");
  }
  bool scheduling = false;
  for (const auto& [id, space] : dedicated_.spaces) {
    if (!space.ue_specific) continue;
    if (space.fallback) faults.emplace_back("fallback DCIs in a UE-specific search space");
    if (dedicated_.tci_present.count(space.coreset) == 0) {
      faults.emplace_back("a UE-specific search space without its CORESET");
    }
    scheduling |= !space.fallback;
  }
  if (!scheduling) faults.emplace_back("no search space for DCI 0_1 and 1_1");
}

void DciAudit::compare_lists(const CellConfig& cell, const UeL2Config& ue,
                             std::vector<std::string>& faults) const {
  const auto compare = [&](std::string_view what, bool same) {
    if (!same) faults.push_back(std::string(what) + " differs from the one of ran-slot");
  };
  const auto allocs_of = [](const auto& list) {
    Allocs allocs;
    for (const TimeAlloc& alloc : list) {
      allocs.push_back({alloc.k, alloc.start_symbol, alloc.n_symbols});
    }
    return allocs;
  };
  const auto same = [](const std::vector<long>& of_the_ue, const auto& of_the_gnb) {
    return std::equal(of_the_ue.begin(), of_the_ue.end(), of_the_gnb.begin(), of_the_gnb.end(),
                      [](long a, uint8_t b) { return a == b; });
  };
  const Pdsch pdsch = dedicated_.pdsch.value_or(Pdsch{});
  const Pusch pusch = dedicated_.pusch.value_or(Pusch{});
  compare("the TDRA list of 1_0", common_dl_allocs_ == allocs_of(cell.pdsch_alloc));
  compare("the TDRA list of 0_0", common_ul_allocs_ == allocs_of(cell.pusch_alloc));
  compare("the TDRA list of 1_1",
          pdsch.allocs.value_or(common_dl_allocs_) == allocs_of(ue.pdsch.alloc));
  compare("the TDRA list of 0_1",
          pusch.allocs.value_or(common_ul_allocs_) == allocs_of(ue.pusch.alloc));
  compare("the list of HARQ timings", same(dedicated_.harq_timings, ue.pucch.dl_data_to_ul_ack));
  for (const auto& [id, ids] : {std::pair(0L, &ue.pucch.set0), std::pair(1L, &ue.pucch.set1)}) {
    const auto set = dedicated_.pucch_sets.find(id);
    compare("PUCCH resource set " + std::to_string(id),
            same(set != dedicated_.pucch_sets.end() ? set->second : std::vector<long>{}, *ids));
  }
  const auto table = [](McsTable of) { return of == McsTable::Qam256 ? "qam256" : ""; };
  compare("the MCS table of 1_1", pdsch.mcs_table == table(ue.pdsch.mcs_table));
  compare("the MCS table of 0_1", pusch.mcs_table == table(ue.pusch.mcs_table));

  for (const auto& [id, ports] : dedicated_.srs_resources) {
    if (ports != "port1") faults.emplace_back("an SRS resource of more than one port");
  }
  if (dedicated_.srs_sets.size() > 1) faults.emplace_back("more than one SRS resource set");
  // Without the scheme or the resource the UE cannot be scheduled with 0_1 (TS 38.214 6.1.1).
  if ((pusch.codebook && n_srs_resources() > 0) != ue.srs.enabled) {
    faults.emplace_back(ue.srs.enabled ? "0_1 lacks txConfig or the SRS resource"
                                       : "0_1 can be used although srs.enabled is false");
  }
}

void DciAudit::compare_values(const DciSizes& sizes, const Formats& formats,
                              std::vector<std::string>& faults) const {
  const auto compare = [&](const std::string& format, const std::vector<Field>& fields,
                           const std::optional<DciPayload>& payload,
                           const std::vector<int>& expected) {
    if (!payload || fields.size() != expected.size()) {
      faults.push_back(format + ": ran-slot cannot pack the example");
      return;
    }
    size_t at = 0;
    for (size_t i = 0; i < fields.size(); ++i) {
      int value = 0;
      for (int bit = 0; bit < fields[i].width; ++bit, ++at) {
        value = 2 * value + (payload->bits.at(at / 8) >> (7 - at % 8) & 1);
      }
      if (value != expected[i]) {
        faults.push_back(format + ", " + fields[i].name + ": the UE reads " +
                         std::to_string(value) + ", ran-slot wrote " + std::to_string(expected[i]));
      }
    }
  };
  // The largest value of a field whose width follows a list, and else values that differ from those
  // of the neighbours
  const auto last = [](const std::vector<Field>& fields, std::string_view name) {
    const auto field = std::find_if(fields.begin(), fields.end(),
                                    [&](const Field& candidate) { return candidate.name == name; });
    return static_cast<uint8_t>((1 << field->width) - 1);
  };
  const uint8_t dl_time = last(formats.dci_1_1, "TDRA"), ul_time = last(formats.dci_0_1, "TDRA");
  const uint8_t k1 = last(formats.dci_1_1, "HARQ timing");
  const RbRange rb{.start = 3, .n_rb = 20};
  const auto riv = [&](int n_rb) { return riv_of(n_rb, rb.start, rb.n_rb); };
  const PdschAlloc pdsch{.rb = rb, .time_alloc = 9, .vrb_interleaved = true, .mcs = 21};

  compare(
      "0_0", formats.dci_0_0,
      pack_0_0(
          sizes.css,
          {.rb = rb, .time_alloc = 9, .mcs = 21, .ndi = true, .rv = 2, .harq_id = 11, .tpc = 1}),
      {0, riv(ul_bwp_n_rb_), 9, 0, 21, 1, 2, 11, 1});
  compare("1_0", formats.dci_1_0,
          pack_1_0(sizes.css, {.pdsch = pdsch,
                               .ndi = true,
                               .rv = 2,
                               .harq_id = 11,
                               .dai = 1,
                               .tpc = 2,
                               .pucch_resource = 5,
                               .harq_timing = 6}),
          {1, riv(coreset0_n_rb_), 9, 1, 21, 1, 2, 11, 1, 2, 5, 6});
  compare("0_1", formats.dci_0_1,
          pack_0_1(sizes.dci_0_1, {.rb = rb,
                                   .time_alloc = ul_time,
                                   .mcs = 21,
                                   .ndi = true,
                                   .rv = 2,
                                   .harq_id = 11,
                                   .dai = 1,
                                   .tpc = 2,
                                   .antenna_ports = 5,
                                   .n_scid = 1}),
          // No hopping, SRS, CSI request or beta_offset; with UL-SCH
          {0, riv(ul_bwp_n_rb_), ul_time, 0, 21, 1, 2, 11, 1, 2, 0, 5, 0, 0, 0, 1, 1});
  compare("1_1", formats.dci_1_1,
          pack_1_1(sizes.dci_1_1, {.rb = rb,
                                   .time_alloc = dl_time,
                                   .mcs = 21,
                                   .ndi = true,
                                   .rv = 2,
                                   .harq_id = 11,
                                   .dai = 1,
                                   .tpc = 2,
                                   .pucch_resource = 5,
                                   .harq_timing = k1,
                                   .antenna_ports = 11,
                                   .n_scid = 1}),
          // Not interleaved, no bundling size, TCI or SRS request
          {1, riv(dl_bwp_n_rb_), dl_time, 0, 0, 21, 1, 2, 11, 1, 2, 5, k1, 11, 0, 0, 1});
}

testing::AssertionResult DciAudit::agrees(const CellConfig& cell, const UeL2Config& ue) const {
  std::vector<std::string> faults = problems_;
  const auto finish = [&] {
    testing::AssertionResult result =
        faults.empty() ? testing::AssertionSuccess() : testing::AssertionFailure();
    for (const std::string& fault : faults) result << "\n  " << fault;
    return result;
  };
  const auto compare = [&](std::string_view what, int of_the_ue, int of_the_gnb) {
    if (of_the_ue != of_the_gnb) {
      faults.push_back(std::string(what) + ": " + std::to_string(of_the_ue) +
                       " from the messages, " + std::to_string(of_the_gnb) + " in dci_sizes()");
    }
  };
  const auto size_of = [](const std::vector<Field>& fields) {
    return std::accumulate(fields.begin(), fields.end(), 0,
                           [](int sum, const Field& field) { return sum + field.width; });
  };

  compare_search_spaces(faults);
  if (!dedicated_.pdsch || dedicated_.pdsch->dmrs_type == 0 || !dedicated_.pusch ||
      dedicated_.pusch->dmrs_type == 0 || dedicated_.harq_timings.empty() ||
      dedicated_.harq_codebook.empty()) {
    faults.emplace_back("no PDSCH, PUSCH, PUCCH or HARQ-ACK configuration for DCI 0_1 and 1_1");
    return finish();
  }
  compare_lists(cell, ue, faults);

  const auto computed = dci_sizes(cell, ue);
  if (!computed) {
    faults.emplace_back("dci_sizes() rejects the configuration");
    return finish();
  }
  const DciSizes& sizes = computed.value();
  // 7.3.1.0: step 0 pads 0_0, which is the shorter one with every CORESET 0. The other steps have
  // nothing to do without fallback DCIs in a UE-specific search space.
  const Formats fields = formats();
  if (size_of(fields.dci_0_0) > size_of(fields.dci_1_0)) faults.emplace_back("0_0 has to be cut");
  compare("0_0 and 1_0, size", size_of(fields.dci_1_0), sizes.css.payload_bits);
  compare("0_1, size", size_of(fields.dci_0_1), sizes.dci_0_1.payload_bits);
  compare("1_1, size", size_of(fields.dci_1_1), sizes.dci_1_1.payload_bits);
  if (faults.empty()) compare_values(sizes, fields, faults);
  return finish();
}

}  // namespace gstack::ran::test
