// What the int8 max-log LLRs cost against exact ones: the SNR by which a coded block needs more
// power until it is received as often. The same blocks and the same noise pass through demap() and
// through a floating point log-MAP demapper, and one sum-product decoder reads both.

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <span>
#include <string>
#include <vector>

#include "phy/modulation/demapper.h"
#include "tests/phy/modulation/coded_link.h"
#include "tests/vectors/io/vector_file.h"

namespace gstack::phy {
namespace {

constexpr size_t kIterations = 8;  // phy.md 4.1

struct Exact {
  explicit Exact(uint8_t qam_order) : axis(qam_order) {}
  void operator()(std::span<const cf32> symbols, double noise_var, std::span<float> llr) const {
    test::log_map(axis, symbols, noise_var, llr);
  }
  test::AxisLevels axis;
};

struct Quantized {
  explicit Quantized(uint8_t order) : qam_order(order) {}
  void operator()(std::span<const cf32> symbols, double noise_var, std::span<float> llr) const {
    const std::vector<float> noise_vars(symbols.size(), static_cast<float>(noise_var));
    std::vector<int8_t> steps(llr.size());
    demap(qam_order, symbols, noise_vars, kLlrScale, steps);
    std::transform(steps.begin(), steps.end(), llr.begin(),
                   [](int8_t step) { return static_cast<float>(step) / kLlrScale; });
  }
  uint8_t qam_order;
};

struct Case {
  const char* name;
  uint8_t qam_order;
  test::Code code;
  double snr_db;       // where the exact LLRs lose about one block in 100
  double max_loss_db;  // of the int8 LLRs
};

// Lowest and highest code rate of every modulation in TS 38.214 V17.16.0 Tables 5.1.3.1-1 and -2,
// for QPSK two codes of decoders/ldpc_bler.vec. The max-log approximation costs most at low rates
// of 16QAM and 64QAM; elsewhere, and for QPSK, where it is exact, only the steps are left.
// The curves of three codes are so flat that 0.05 dB would be lost in the statistics.
constexpr Case kCases[] = {
    {"qpsk_0p21", 2, {2, 20, 112, 528}, -1.8, 0.1},
    {"qpsk_0p46", 2, {2, 104, 1000, 2200}, 1.25, 0.05},
    {"qam16_0p33", 4, {2, 104, 1000, 3012}, 4.2, 0.15},
    {"qam16_0p64", 4, {2, 104, 1000, 1556}, 9.35, 0.05},
    {"qam64_0p43", 6, {2, 104, 1000, 2340}, 9.9, 0.15},
    {"qam64_0p93", 6, {1, 48, 1056, 1140}, 20.45, 0.1},
    {"qam256_0p67", 8, {2, 104, 1000, 1504}, 19.45, 0.05},
    {"qam256_0p92", 8, {1, 48, 1056, 1144}, 26.15, 0.1},
};

class DemapperLoss : public testing::TestWithParam<Case> {};
constexpr const auto case_name = [](const auto& info) { return std::string(info.param.name); };
INSTANTIATE_TEST_SUITE_P(Phy, DemapperLoss, testing::ValuesIn(kCases), case_name);

TEST_P(DemapperLoss, StaysBelowTheLimit) {
  const Case& c = GetParam();
  constexpr int kBlocks = 2000;
  test::CodedLink link(c.qam_order, c.code, kIterations, 1);
  const Exact exact(c.qam_order);
  const Quantized quantized(c.qam_order);
  int lost_exact = 0;
  int lost_quantized = 0;
  for (int block = 0; block < kBlocks; ++block) {
    link.next_block();
    lost_exact += link.transmit(c.snr_db, exact) ? 0 : 1;
    lost_quantized += link.transmit(c.snr_db + c.max_loss_db, quantized) ? 0 : 1;
  }
  std::printf("%s: %d of %d blocks lost at %.2f dB with exact LLRs, %d at %.2f dB with int8\n",
              c.name, lost_exact, kBlocks, c.snr_db, lost_quantized, c.snr_db + c.max_loss_db);
  // The comparison says something only if neither side is at its floor.
  EXPECT_GE(lost_exact, kBlocks / 300);
  EXPECT_LE(lost_exact, kBlocks / 30);
  EXPECT_LE(lost_quantized, lost_exact);
}

// The decoder of this test against the one of tests/reference, on a code of its BLER curves.
TEST(CodedLink, MatchesTheReferenceDecoder) {
  const auto file = vectors::VectorFile::open("decoders/ldpc_bler.vec");
  const auto& c = file["tbs984_rate_0p46"];
  const test::Code code{.base_graph = static_cast<uint8_t>(c["base_graph"].integer()),
                        .z = static_cast<uint16_t>(c["z"].integer()),
                        .info_bits = static_cast<uint16_t>(c["info_bits"].integer()),
                        .e = static_cast<uint32_t>(c["e"].integer())};
  const auto snr_db = c["snr_db"].array<double>();
  const auto blocks = c["blocks"].array<uint32_t>();
  const auto errors = c["errors"].array<uint32_t>();  // [snr][iterations - 1]
  const size_t max_iterations = errors.size() / snr_db.size();
  const Exact exact(2);
  size_t checked = 0;
  for (size_t point = 0; point < snr_db.size(); ++point) {
    const double expected =
        static_cast<double>(errors[point * max_iterations + kIterations - 1]) / blocks[point];
    if (expected < 0.02 || expected > 0.5) {
      continue;
    }
    constexpr int kBlocks = 1000;
    test::CodedLink link(2, code, kIterations, point);
    int lost = 0;
    for (int block = 0; block < kBlocks; ++block) {
      link.next_block();
      lost += link.transmit(snr_db[point], exact) ? 0 : 1;
    }
    // Four standard deviations of the difference of two binomial estimates.
    const double deviation =
        std::sqrt(expected * (1 - expected) * (1.0 / kBlocks + 1.0 / blocks[point]));
    EXPECT_NEAR(static_cast<double>(lost) / kBlocks, expected, 4 * deviation) << snr_db[point];
    ++checked;
  }
  EXPECT_GE(checked, 3U);
}

}  // namespace
}  // namespace gstack::phy
