#include "ran/rrc/codec/capability.h"

#include <gtest/gtest.h>
#include <rrc_BandCombination.h>
#include <rrc_BandCombinationList.h>
#include <rrc_BandParameters.h>
#include <rrc_FeatureSet.h>
#include <rrc_FeatureSetCombination.h>
#include <rrc_FeatureSetDownlink.h>
#include <rrc_FeatureSetDownlinkPerCC.h>
#include <rrc_FeatureSets.h>
#include <rrc_FeatureSetsPerBand.h>
#include <rrc_UE-NR-Capability.h>
#include <time.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>

#include "common/asn1/asn1.h"
#include "ran/rrc/codec/uplink.h"
#include "tests/ran/rrc_codec/support.h"

namespace gstack::ran::rrc::test {
namespace {

UeCapabilities read(const std::string& name, uint16_t band = 78) {
  const Result<UeCapabilities> capabilities = read_capabilities(uplink(name), band);
  if (!capabilities) throw std::runtime_error(name + ": " + capabilities.error().message);
  return capabilities.value();
}

TEST(RrcCapability, EveryFieldThatTheGnbUses) {
  const UeCapabilities ue = read("capability_full");
  EXPECT_TRUE(ue.pdsch_256qam);
  EXPECT_TRUE(ue.pusch_256qam);
  EXPECT_TRUE(ue.voice_over_nr);
  EXPECT_TRUE(ue.long_drx);
  EXPECT_TRUE(ue.um_short_sn);
  EXPECT_TRUE(ue.um_long_sn);
  EXPECT_TRUE(ue.pdcp_short_sn);
  EXPECT_TRUE(ue.rohc_rtp);
  EXPECT_TRUE(ue.rohc_udp);
  EXPECT_EQ(ue.rohc_max_contexts, 16);
  EXPECT_TRUE(ue.recommended_bit_rate);
  EXPECT_TRUE(ue.delay_budget_reporting);
  EXPECT_EQ(ue.max_mimo_layers_dl, 4);  // the best of the sets for n78, not the 8 of n41
}

TEST(RrcCapability, OtherBand) {
  const UeCapabilities ue = read("capability_full", 41);
  EXPECT_FALSE(ue.pusch_256qam);
  EXPECT_EQ(ue.max_mimo_layers_dl, 8);
  EXPECT_EQ(read("capability_full", 1).max_mimo_layers_dl, 1);
}

// n41 with 8 layers and n78 with 2 in one combination
TEST(RrcCapability, BandsOfOneCombination) {
  EXPECT_EQ(read("capability_combined", 41).max_mimo_layers_dl, 8);
  EXPECT_EQ(read("capability_combined", 78).max_mimo_layers_dl, 2);
}

// 2300 combinations of 32 bands n78 that all name one combination of 32 * 128 sets, each of 32
// carriers. It fits into the 16 segments of 9000 octets that a UE may send.
Bytes longest_capability() {
  asn1::UnknownValues unknown;
  auto decoded = asn1::decode_uper<rrc_UE_NR_Capability_t>(uplink("capability_minimal"), unknown);
  if (!decoded) throw std::runtime_error(decoded.error().message);
  rrc_UE_NR_Capability_t& ue = *decoded.value();
  auto& combinations = asn1::emplace(ue.rf_Parameters.supportedBandCombinationList);
  for (int i = 0; i < 2300; ++i) {
    auto& combination = asn1::append(combinations);  // featureSetCombination 0
    for (int band = 0; band < 32; ++band) {
      auto& item = asn1::append(combination.bandList);
      asn1::choose(item, rrc_BandParameters_PR_nr, item.choice.nr).bandNR = 78;
    }
  }
  auto& bands = asn1::append(asn1::emplace(ue.featureSetCombinations));
  for (int band = 0; band < 32; ++band) {
    auto& sets = asn1::append(bands);
    for (int i = 0; i < 128; ++i) {
      auto& set = asn1::append(sets);
      asn1::choose(set, rrc_FeatureSet_PR_nr, set.choice.nr).downlinkSetNR = 1;
    }
  }
  auto& features = asn1::emplace(ue.featureSets);
  auto& downlink = asn1::append(asn1::emplace(features.featureSetsDownlink));
  for (int i = 0; i < 32; ++i) asn1::append(downlink.featureSetListPerDownlinkCC) = i == 31 ? 2 : 1;
  auto& carriers = asn1::emplace(features.featureSetsDownlinkPerCC);
  for (const long layers : {rrc_MIMO_LayersDL_twoLayers, rrc_MIMO_LayersDL_eightLayers}) {
    auto& carrier = asn1::append(carriers);
    carrier.supportedSubcarrierSpacingDL = rrc_SubcarrierSpacing_kHz30;
    asn1::choose(carrier.supportedBandwidthDL, rrc_SupportedBandwidth_PR_fr1,
                 carrier.supportedBandwidthDL.choice.fr1) = rrc_SupportedBandwidth__fr1_mhz40;
    asn1::emplace(carrier.maxNumberMIMO_LayersPDSCH) = layers;
  }
  Bytes octets(size_t{16} * 9000);
  const Result<size_t> size = asn1::encode_uper(ue, octets);
  if (!size) throw std::runtime_error(size.error().message);
  octets.resize(size.value());
  return octets;
}
// Least time of three runs on the CPU
double read_ms(const Bytes& octets, uint16_t band, uint8_t layers) {
  const auto now_ms = [] {
    timespec now{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &now);
    return 1e3 * static_cast<double>(now.tv_sec) + 1e-6 * static_cast<double>(now.tv_nsec);
  };
  double least = 1e9;
  for (int run = 0; run < 3; ++run) {
    const double start = now_ms();
    const Result<UeCapabilities> ue = read_capabilities(octets, band);
    least = std::min(least, now_ms() - start);
    if (!ue) throw std::runtime_error(ue.error().message);
    EXPECT_EQ(ue.value().max_mimo_layers_dl, layers);
  }
  return least;
}
// The search costs less than the decoding, whatever the UE lets point at what. Without band n77
// in the message there is nothing to search.
TEST(RrcCapability, TimeDoesNotMultiply) {
  const Bytes octets = longest_capability();
  EXPECT_GT(octets.size(), 130000U);
  const double decoding_ms = read_ms(octets, 77, 1);
  const double all_ms = read_ms(octets, 78, 8);
  EXPECT_LT(all_ms, 2 * decoding_ms) << decoding_ms;
  std::printf("read_capabilities of %zu octets: %.1f ms, without the band %.1f ms\n", octets.size(),
              all_ms, decoding_ms);
}

// longDRX-Cycle for TDD and voiceOverNR for FR1 only
TEST(RrcCapability, ContainersForOneMode) {
  const UeCapabilities ue = read("capability_modes");
  EXPECT_TRUE(ue.long_drx);
  EXPECT_TRUE(ue.voice_over_nr);
  EXPECT_FALSE(ue.recommended_bit_rate);
  EXPECT_FALSE(ue.delay_budget_reporting);
  EXPECT_EQ(ue.max_mimo_layers_dl, 1);
}

TEST(RrcCapability, NothingOptional) {
  const UeCapabilities ue = read("capability_minimal");
  EXPECT_FALSE(ue.pdsch_256qam || ue.pusch_256qam || ue.voice_over_nr || ue.long_drx ||
               ue.um_short_sn || ue.um_long_sn || ue.pdcp_short_sn || ue.rohc_rtp || ue.rohc_udp ||
               ue.recommended_bit_rate || ue.delay_budget_reporting);
  EXPECT_EQ(ue.rohc_max_contexts, 2);
  EXPECT_EQ(ue.max_mimo_layers_dl, 1);
}

TEST(RrcCapability, LaterReleaseIsReadAsFarAsItIsKnown) {
  const UeCapabilities ue = read("capability_later_release");
  EXPECT_TRUE(ue.voice_over_nr);
  EXPECT_TRUE(ue.pdsch_256qam);
  EXPECT_EQ(ue.max_mimo_layers_dl, 4);
}

TEST(RrcCapability, BrokenContainer) {
  Bytes octets = uplink("capability_full");
  octets.resize(octets.size() / 2);
  const auto capabilities = read_capabilities(octets, 78);
  ASSERT_FALSE(capabilities);
  EXPECT_EQ(capabilities.error().code, Errc::parse_error);
}

TEST(RrcCapability, InformationMessage) {
  const auto decoded = decode_ul_dcch(uplink("ue_capability_information"));
  ASSERT_TRUE(decoded) << decoded.error().message;
  const auto& information = std::get<CapabilityInformation>(decoded.value());
  EXPECT_EQ(information.transaction, 1);
  ASSERT_EQ(information.rats.size(), 1U);
  EXPECT_EQ(information.rats[0].rat, RatCapability::Rat::Nr);
  EXPECT_EQ(information.rats[0].container, uplink("capability_full"));
  const auto empty = decode_ul_dcch(uplink("ue_capability_information_empty"));
  ASSERT_TRUE(empty);
  EXPECT_TRUE(std::get<CapabilityInformation>(empty.value()).rats.empty());
}

// UERadioAccessCapabilityInformation, whose OCTET STRING has a length of one octet, of two octets
// or fragments.
TEST(RrcCapability, RadioCapabilityOfNgap) {
  for (const auto& [name, size] : {std::pair{"short", 20}, std::pair{"medium", 5000},
                                   std::pair{"long", 40000}, std::pair{"fragments", 32764}}) {
    RatCapability nr{.rat = RatCapability::Rat::Nr, .container = Bytes(static_cast<size_t>(size))};
    for (int i = 0; i < size; ++i) {
      nr.container[static_cast<size_t>(i)] = static_cast<uint8_t>(7 * i + i / 256);
    }
    const Bytes octets = uplink(std::string("radio_capability_") + name);
    expect_octets(encode_radio_capability({&nr, 1}), octets);
    const auto decoded = decode_radio_capability(octets);
    ASSERT_TRUE(decoded) << name << ": " << decoded.error().message;
    ASSERT_EQ(decoded.value().size(), 1U);
    EXPECT_EQ(decoded.value()[0].rat, RatCapability::Rat::Nr);
    EXPECT_EQ(decoded.value()[0].container, nr.container);
  }
}

TEST(RrcCapability, BrokenRadioCapability) {
  const Bytes octets = uplink("radio_capability_short");
  for (size_t size = 0; size < octets.size(); ++size) {
    const auto decoded = decode_radio_capability(std::span(octets).first(size));
    ASSERT_FALSE(decoded) << size;
    EXPECT_EQ(decoded.error().code, Errc::parse_error) << size;
  }
  const Bytes future = {0x80, 0, 0};
  EXPECT_EQ(decode_radio_capability(future).error().code, Errc::unsupported);
  const Bytes five_fragments = {0x06, 0x28, 0, 0};  // 5 bits, then 0xC5
  EXPECT_EQ(decode_radio_capability(five_fragments).error().code, Errc::parse_error);
}

}  // namespace
}  // namespace gstack::ran::rrc::test
