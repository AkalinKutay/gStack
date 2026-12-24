// Gain of the list decoder over successive cancellation (phy.md 8.2, "SCL kazancı"): with eight
// paths it must come within 0.2 dB of a floating point list decoder, for each of the six codes. A
// decoder that has lost paths does not pass.

#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

#include "common/rt/guard.h"
#include "phy/polar/encoder_uci.h"
#include "phy/polar/polar_scl.h"
#include "tests/common/rt_guard/require.h"
#include "tests/phy/polar/polar_test_util.h"

GSTACK_REQUIRE_RT_GUARD();

namespace gstack::phy {
namespace {

struct Gain {
  const char* name;  // in decoders/polar_bler.vec
  double floating_point_db;
};
// phy.md 8.2.
constexpr Gain kGains[] = {{"a12_e64", 2.07},  {"a19_e128", 2.00},  {"a22_e288", 1.88},
                           {"a40_e160", 2.02}, {"a100_e512", 1.53}, {"a300_e1000", 1.10}};
constexpr double kAllowedLossDb = 0.2;
// The limit is then 100 lost blocks, known to 10 % or 0.02 to 0.06 dB.
constexpr uint32_t kBlocks = 10000;

class PolarGain : public testing::TestWithParam<Gain> {};
constexpr const auto code_name = [](const auto& info) { return std::string(info.param.name); };
INSTANTIATE_TEST_SUITE_P(Phy, PolarGain, testing::ValuesIn(kGains), code_name);

// Where the curve of the successive cancellation decoder crosses 10^-2, linear in log BLER.
double reference_snr_db(const vectors::Case& c) {
  const auto snr = c["snr_db"].array<double>();
  const auto blocks = c["blocks"].array<uint32_t>();
  const auto errors = c["errors"].array<uint32_t>();
  for (size_t i = 1; i < snr.size(); ++i) {
    const double before = std::log10(static_cast<double>(errors[i - 1]) / blocks[i - 1]);
    const double after = std::log10(static_cast<double>(errors[i]) / blocks[i]);
    if (before >= -2 && after < -2) {
      return snr[i - 1] + (before + 2) / (before - after) * (snr[i] - snr[i - 1]);
    }
  }
  throw std::runtime_error("the curve does not cross 0.01");
}

TEST_P(PolarGain, ReachesTheFloatingPointDecoder) {
  const auto file = vectors::VectorFile::open("decoders/polar_bler.vec");
  const auto& c = file[GetParam().name];
  const auto k = static_cast<size_t>(c["k"].integer());
  const auto e = static_cast<size_t>(c["e"].integer());
  const size_t a_bits = k - (k <= 25 ? 6 : 11);
  const double snr_db = reference_snr_db(c) - GetParam().floating_point_db + kAllowedLossDb;

  std::mt19937_64 random(k);
  const auto decoder = std::make_unique<PolarSclDecoder>();
  uint32_t errors = 0;
  for (uint32_t block = 0; block < kBlocks; ++block) {
    const std::vector<uint8_t> a = test::pack(test::random_bits(random, a_bits));
    std::vector<uint8_t> packed((e + 7) / 8);
    ASSERT_TRUE(uci_polar_encode(a.data(), a_bits, e, packed.data()));
    test::Bits g(e);
    for (size_t i = 0; i < e; ++i) {
      g[i] = static_cast<uint8_t>(packed[i / 8] >> (7 - i % 8) & 1);
    }
    const std::vector<int8_t> llr = test::receive(random, g, snr_db, 8);
    std::vector<uint8_t> decoded(a.size());
    const bool valid = [&] {
      const rt::RtScope scope;
      return decoder->decode_uci(a_bits, e, llr.data(), decoded.data());
    }();
    errors += valid && decoded == a ? 0U : 1U;
  }
  RecordProperty("snr_db", std::to_string(snr_db));
  RecordProperty("errors", std::to_string(errors));
  std::printf("%s: %.2f dB, %u of %u blocks lost\n", GetParam().name, snr_db, errors, kBlocks);
  EXPECT_LE(errors, kBlocks / 100);
}

}  // namespace
}  // namespace gstack::phy
