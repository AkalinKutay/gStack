#include "ran/rrc/codec/capability.h"

#include <rrc_BandCombination.h>
#include <rrc_BandCombinationList.h>
#include <rrc_BandNR.h>
#include <rrc_BandParameters.h>
#include <rrc_FeatureSet.h>
#include <rrc_FeatureSetCombination.h>
#include <rrc_FeatureSetDownlink.h>
#include <rrc_FeatureSetDownlinkPerCC.h>
#include <rrc_FeatureSets.h>
#include <rrc_FeatureSetsPerBand.h>
#include <rrc_IMS-Parameters.h>
#include <rrc_IMS-ParametersFRX-Diff.h>
#include <rrc_MAC-Parameters.h>
#include <rrc_MAC-ParametersCommon.h>
#include <rrc_MAC-ParametersXDD-Diff.h>
#include <rrc_Phy-Parameters.h>
#include <rrc_Phy-ParametersFR1.h>
#include <rrc_RLC-Parameters.h>
#include <rrc_UE-CapabilityRAT-Container.h>
#include <rrc_UE-CapabilityRAT-ContainerList.h>
#include <rrc_UE-NR-Capability-v1530.h>
#include <rrc_UE-NR-Capability-v1540.h>
#include <rrc_UE-NR-Capability.h>
#include <rrc_UE-NR-CapabilityAddFRX-Mode-v1540.h>
#include <rrc_UE-NR-CapabilityAddXDD-Mode.h>

#include <algorithm>
#include <array>
#include <iterator>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "ran/rrc/codec/fields.h"
#include "ran/rrc/codec/rat_container.h"

namespace gstack::ran::rrc {
namespace {

// --- UE-NR-Capability -------------------------------------------------------------------------

bool long_drx(const rrc_MAC_ParametersXDD_Diff_t* mac) {
  return mac != nullptr && mac->longDRX_Cycle != nullptr;
}
bool voice(const rrc_IMS_ParametersFRX_Diff_t* ims) {
  return ims != nullptr && ims->voiceOverNR != nullptr;
}

// Most layers per PDSCH in any carrier of the band, over all band combinations. The path is
// BandCombination -> FeatureSetCombination -> FeatureSetDownlink -> FeatureSetDownlinkPerCC; the
// ids are places in the lists, from 0 for combinations and from 1 for sets, and come from the UE.
// Thousands of combinations may name the same long list, so the layers of each FeatureSetDownlink
// and of each band in a FeatureSetCombination are found once and only looked up afterwards.
uint8_t mimo_layers(const rrc_UE_NR_Capability_t& ue, uint16_t band) {
  const auto* const combinations = ue.rf_Parameters.supportedBandCombinationList;
  const auto* const sets = ue.featureSets;
  if (combinations == nullptr || ue.featureSetCombinations == nullptr || sets == nullptr ||
      sets->featureSetsDownlink == nullptr || sets->featureSetsDownlinkPerCC == nullptr) {
    return 1;
  }
  constexpr std::array<uint8_t, 3> kLayers{2, 4, 8};  // MIMO-LayersDL
  const auto carriers = items(*sets->featureSetsDownlinkPerCC);
  std::vector<uint8_t> of_downlink;
  for (const rrc_FeatureSetDownlink_t* const downlink : items(*sets->featureSetsDownlink)) {
    uint8_t most = 1;
    for (const long* const cc : items(downlink->featureSetListPerDownlinkCC)) {
      if (*cc < 1 || static_cast<size_t>(*cc) > carriers.size()) continue;
      const long* const layers = carriers[static_cast<size_t>(*cc - 1)]->maxNumberMIMO_LayersPDSCH;
      if (layers == nullptr || *layers < 0 || *layers >= std::ssize(kLayers)) continue;
      most = std::max(most, kLayers[static_cast<size_t>(*layers)]);
    }
    of_downlink.push_back(most);
  }
  std::vector<std::vector<uint8_t>> of_combination;  // for each band of it, in its order
  for (const rrc_FeatureSetCombination_t* const combination : items(*ue.featureSetCombinations)) {
    std::vector<uint8_t> of_band;
    for (const rrc_FeatureSetsPerBand_t* const per_band : items(*combination)) {
      uint8_t most = 1;
      for (const rrc_FeatureSet_t* const set : items(*per_band)) {
        if (set->present != rrc_FeatureSet_PR_nr) continue;
        const long id = set->choice.nr->downlinkSetNR;  // 0: no carrier in the band
        if (id < 1 || static_cast<size_t>(id) > of_downlink.size()) continue;
        most = std::max(most, of_downlink[static_cast<size_t>(id - 1)]);
      }
      of_band.push_back(most);
    }
    of_combination.push_back(std::move(of_band));
  }
  uint8_t most = 1;
  for (const rrc_BandCombination_t* const combination : items(*combinations)) {
    const long id = combination->featureSetCombination;
    if (id < 0 || static_cast<size_t>(id) >= of_combination.size()) continue;
    const std::vector<uint8_t>& of_band = of_combination[static_cast<size_t>(id)];
    const auto bands = items(combination->bandList);
    for (size_t i = 0; i < std::min(of_band.size(), bands.size()); ++i) {
      if (bands[i]->present == rrc_BandParameters_PR_nr && bands[i]->choice.nr->bandNR == band) {
        most = std::max(most, of_band[i]);
      }
    }
  }
  return most;
}

uint16_t rohc_contexts(long value) {  // maxNumberROHC-ContextSessions
  constexpr std::array<uint16_t, 14> kSessions{2,  4,  8,   12,  16,  24,   32,
                                               48, 64, 128, 256, 512, 1024, 16384};
  return value >= 0 && value < std::ssize(kSessions) ? kSessions[static_cast<size_t>(value)] : 0;
}

}  // namespace

Result<UeCapabilities> read_capabilities(std::span<const uint8_t> container, uint16_t band) {
  asn1::UnknownValues unknown;
  const auto message = asn1::decode_uper<rrc_UE_NR_Capability_t>(container, unknown);
  if (!message) return message.error();
  const rrc_UE_NR_Capability_t& ue = *message.value();
  UeCapabilities out{};

  const auto& pdcp = ue.pdcp_Parameters;
  out.pdcp_short_sn = pdcp.shortSN != nullptr;
  out.rohc_rtp = pdcp.supportedROHC_Profiles.profile0x0001 != 0;
  out.rohc_udp = pdcp.supportedROHC_Profiles.profile0x0002 != 0;
  out.rohc_max_contexts = rohc_contexts(pdcp.maxNumberROHC_ContextSessions);
  if (const auto* const rlc = ue.rlc_Parameters; rlc != nullptr) {
    out.um_short_sn = rlc->um_WithShortSN != nullptr;
    out.um_long_sn = rlc->um_WithLongSN != nullptr;
  }
  if (const auto* const mac = ue.mac_Parameters; mac != nullptr) {
    out.long_drx = long_drx(mac->mac_ParametersXDD_Diff);
    const auto* const common = mac->mac_ParametersCommon;
    out.recommended_bit_rate =
        common != nullptr && common->ext1 != nullptr && common->ext1->recommendedBitRate != nullptr;
  }
  // What a UE supports in TDD or in FR1 only stands in containers of their own (TS 38.306
  // V17.17.0 4.2.1).
  if (const auto* const tdd = ue.tdd_Add_UE_NR_Capabilities; tdd != nullptr) {
    out.long_drx |= long_drx(tdd->mac_ParametersXDD_Diff);
  }
  const auto* const fr1 = ue.phy_Parameters->phy_ParametersFR1;
  out.pdsch_256qam = fr1 != nullptr && fr1->pdsch_256QAM_FR1 != nullptr;
  for (const rrc_BandNR_t* const item : items(ue.rf_Parameters.supportedBandListNR)) {
    if (item->bandNR == band) out.pusch_256qam |= item->pusch_256QAM != nullptr;
  }
  out.max_mimo_layers_dl = mimo_layers(ue, band);

  const rrc_UE_NR_Capability_v1530_t* const v1530 = ue.nonCriticalExtension;
  if (v1530 == nullptr) return out;
  out.delay_budget_reporting = v1530->delayBudgetReporting != nullptr;
  const rrc_UE_NR_Capability_v1540_t* const v1540 = v1530->nonCriticalExtension;
  if (v1540 == nullptr) return out;
  const auto* const ims = v1540->ims_Parameters;
  const auto* const ims_fr1 = v1540->fr1_Add_UE_NR_Capabilities_v1540;
  out.voice_over_nr = (ims != nullptr && voice(ims->ims_ParametersFRX_Diff)) ||
                      (ims_fr1 != nullptr && voice(ims_fr1->ims_ParametersFRX_Diff));
  return out;
}

// --- UERadioAccessCapabilityInformation -------------------------------------------------------

// Its definition is in NR-InterNodeDefinitions, which src/common/asn1 does not generate: around
// the OCTET STRING there are only the two CHOICEs, 1 and 3 bits, and the bit for the absent
// nonCriticalExtension. All five are 0.
namespace {

constexpr unsigned kPreambleBits = 5;
constexpr size_t kFragment = 16384;  // X.691 11.9.3.8: from here on in multiples of it, up to 4

class BitWriter {
 public:
  void put(uint32_t value, unsigned n_bits) {
    while (n_bits-- > 0) {
      if (used_ % 8 == 0) octets_.push_back(0);
      if ((value >> n_bits & 1) != 0) {
        octets_.back() = static_cast<uint8_t>(octets_.back() | 0x80U >> used_ % 8);
      }
      ++used_;
    }
  }
  Bytes take() { return std::move(octets_); }

 private:
  Bytes octets_;
  size_t used_ = 0;
};
class BitReader {
 public:
  explicit BitReader(std::span<const uint8_t> octets) : octets_(octets) {}
  std::optional<uint32_t> get(unsigned n_bits) {
    if (8 * octets_.size() - used_ < n_bits) return std::nullopt;
    uint32_t value = 0;
    for (; n_bits > 0; --n_bits, ++used_) {
      value = value << 1 | (uint32_t{octets_[used_ / 8]} >> (7 - used_ % 8) & 1U);
    }
    return value;
  }

 private:
  std::span<const uint8_t> octets_;
  size_t used_ = 0;
};

Bytes wrap(std::span<const uint8_t> contents) {
  BitWriter out;
  out.put(0, kPreambleBits);
  for (;;) {
    size_t length = contents.size();
    if (length >= kFragment) {
      const size_t n_fragments = std::min<size_t>(length / kFragment, 4);
      length = n_fragments * kFragment;
      out.put(static_cast<uint32_t>(0xC0 | n_fragments), 8);
    } else if (length >= 128) {
      out.put(static_cast<uint32_t>(0x8000 | length), 16);
    } else {
      out.put(static_cast<uint32_t>(length), 8);
    }
    for (const uint8_t octet : contents.first(length)) out.put(octet, 8);
    contents = contents.subspan(length);
    if (length < kFragment) return out.take();  // the last length is always below it
  }
}
Result<Bytes> unwrap(std::span<const uint8_t> octets) {
  const Error broken{Errc::parse_error, "UERadioAccessCapabilityInformation: broken"};
  BitReader in(octets);
  const auto choices = in.get(4);
  const auto extension = in.get(1);  // follows the contents, so it does not matter here
  if (!choices || !extension) return broken;
  if (*choices != 0) {
    return Error{Errc::unsupported, "UERadioAccessCapabilityInformation: critical extension"};
  }
  Bytes contents;
  for (bool more = true; more;) {
    const auto first = in.get(8);
    if (!first) return broken;
    size_t length = *first;
    more = false;
    if ((*first & 0xC0) == 0xC0) {
      const size_t n_fragments = *first & 0x3F;
      if (n_fragments < 1 || n_fragments > 4) return broken;
      length = n_fragments * kFragment;
      more = true;
    } else if ((*first & 0x80) != 0) {
      const auto second = in.get(8);
      if (!second) return broken;
      length = (*first & 0x3F) << 8 | *second;
    }
    for (size_t i = 0; i < length; ++i) {
      const auto octet = in.get(8);
      if (!octet) return broken;
      contents.push_back(static_cast<uint8_t>(*octet));
    }
  }
  return contents;
}

}  // namespace

Result<Bytes> encode_radio_capability(std::span<const RatCapability> rats) {
  const auto list = asn1::make<rrc_UE_CapabilityRAT_ContainerList_t>();
  size_t size = 64;  // more than the list has besides the containers
  for (const RatCapability& rat : rats) {
    auto& item = asn1::append(*list);
    item.rat_Type = static_cast<long>(rat.rat);
    set_octets(item.ue_CapabilityRAT_Container, rat.container);
    size += rat.container.size() + 8;
  }
  const Result<Bytes> contents = to_octets(*list, size);
  if (!contents) return contents.error();
  return wrap(contents.value());
}

Result<std::vector<RatCapability>> decode_radio_capability(std::span<const uint8_t> octets) {
  const Result<Bytes> contents = unwrap(octets);
  if (!contents) return contents.error();
  asn1::UnknownValues unknown;
  const auto list =
      asn1::decode_uper<rrc_UE_CapabilityRAT_ContainerList_t>(contents.value(), unknown);
  if (!list) return list.error();
  return rat_capabilities(*list.value());
}

}  // namespace gstack::ran::rrc
