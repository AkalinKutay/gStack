// What the detector derives from a configuration, against values worked out by hand from the
// standard.

#include "phy/uplink/prach_tables.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <functional>
#include <numbers>
#include <span>
#include <utility>

#include "tests/phy/prach/prach_config.h"
#include "tests/vectors/io/vector_file.h"

namespace gstack::phy {
namespace {

constexpr double kStepNs = 1e9 / (512 * 30e3);

// Delay 0 of cyclic shift v in the profile: C_v elements of 1 / (139 * 30 kHz) before its end.
double start_of(size_t shift, uint8_t zcz_config) {
  const double c_v = static_cast<double>(shift) * kPrachShiftStep[zcz_config];
  return std::fmod(512 - c_v * 512 / 139, 512);
}

size_t step_at(double position) {
  return static_cast<size_t>(std::lround(position) + 1'024) % kPrachProfileSize;
}

// N_CS = 46 is 11.03 us, A2 has a cyclic prefix of 9.375 us and B4 one of 15.23 us (phy.md 3.2).
// Eight steps, 0.52 us, are kept for a UE that comes early.
TEST(PrachTables, LongestDelayIsPrefixOrCyclicShift) {
  const PrachTables a2 = make_prach_tables(make_config({.format = kPrachFormatA2}));
  EXPECT_NEAR(a2.max_delay * kStepNs, 9'375, kStepNs);
  // c / 2 * 9.375 us: the 1.4 km of phy.md 3.2.
  EXPECT_NEAR(299'792'458 / 2.0 * a2.max_delay * kStepNs * 1e-9, 1'405, 10);

  const PrachTables b4 = make_prach_tables(make_config({.format = kPrachFormatB4}));
  EXPECT_NEAR(b4.max_delay * kStepNs, 46 / (139 * 30e-6) - 8 * kStepNs, 1.5 * kStepNs);

  // Without cyclic shifts only the prefix counts.
  const PrachTables wide =
      make_prach_tables(make_config({.format = kPrachFormatB4, .zcz_config = 0}));
  EXPECT_NEAR(wide.max_delay * kStepNs, 468.0 / 1'024 / 30e-6, kStepNs);

  // The smallest cell: 2 elements are 480 ns, of which a quarter is for early ones.
  const PrachTables small = make_prach_tables(make_config({.zcz_config = 1}));
  EXPECT_NEAR(small.max_delay * kStepNs, 0.75 * 2 / (139 * 30e-6), kStepNs);
}

TEST(PrachTables, EveryDelayOfTheCellBelongsToItsCyclicShift) {
  for (const uint8_t format : {kPrachFormatA2, kPrachFormatB4}) {
    for (uint8_t zcz = 0; zcz < 16; ++zcz) {
      const PrachTables tables =
          make_prach_tables(make_config({.format = format, .zcz_config = zcz}));
      const size_t n_cs = kPrachShiftStep[zcz];
      ASSERT_EQ(tables.shifts_per_root, n_cs == 0 ? 1 : 139 / n_cs);
      ASSERT_EQ(tables.n_roots, (64 + tables.shifts_per_root - 1) / tables.shifts_per_root);
      size_t searched = 0;
      for (size_t v = 0; v < tables.shifts_per_root; ++v) {
        for (double delay = 0; delay <= tables.max_delay; delay += 0.25) {
          const size_t step = step_at(start_of(v, zcz) + delay);
          ASSERT_EQ(tables.shift[step], v) << +zcz << " delay " << delay;
          // T_A counts 4 steps; the step itself is up to half of one away from the delay.
          ASSERT_NEAR(tables.timing_advance[step], delay / 4, 0.5 + 0.125 + 1e-3) << +zcz;
        }
        searched += static_cast<size_t>(std::ranges::count(tables.shift, static_cast<uint8_t>(v)));
      }
      // Nothing else is searched but the guard, 8 steps on either side.
      EXPECT_LE(searched, tables.shifts_per_root * (size_t{tables.max_delay} + 17));
    }
  }
}

// T_e = 8 * 64 * Tc = 4 steps, TS 38.133 V17.23.0 Table 7.1.2-1.
TEST(PrachTables, EarlyUeKeepsItsPreamble) {
  for (uint8_t zcz = 0; zcz < 16; ++zcz) {
    if (zcz != 0 && kPrachShiftStep[zcz] < 6) {
      continue;  // the whole search window is shorter than T_e on both sides
    }
    const PrachTables tables = make_prach_tables(make_config({.zcz_config = zcz}));
    for (size_t v = 0; v < tables.shifts_per_root; ++v) {
      const size_t step = step_at(start_of(v, zcz) + kPrachProfileSize - 4);
      EXPECT_EQ(tables.shift[step], v) << +zcz;
      EXPECT_EQ(tables.timing_advance[step], 0) << +zcz;
    }
  }
}

// Median of the sum of n unit exponential variables: ln 2, and the solution of (1 + x) exp(-x) =
// 1/2.
TEST(PrachTables, MedianOfTheNoise) {
  EXPECT_NEAR(make_prach_tables(make_config({.n_rx = 1})).noise_median, std::numbers::ln2, 1e-6);
  EXPECT_NEAR(make_prach_tables(make_config({.n_rx = 2})).noise_median, 1.678'347, 1e-6);
}

// The interpolation function of 139 equal lines, sin(pi d) / (139 sin(pi d / 139)).
TEST(PrachTables, LeakageCoversTheSidelobesOfAPeak) {
  const PrachTables tables = make_prach_tables(make_config({}));
  for (size_t step = 0; step < kPrachProfileSize; ++step) {
    const double d = static_cast<double>(step) * 139 / 512;
    const double amplitude = step == 0 ? 1
                                       : std::abs(std::sin(std::numbers::pi * d) /
                                                  (139 * std::sin(std::numbers::pi * d / 139)));
    EXPECT_GE(tables.leakage[step], amplitude) << step;
    EXPECT_EQ(tables.leakage[step], tables.leakage[(512 - step) % 512]) << step;
  }
  EXPECT_LT(tables.leakage[256], 0.01F);
}

TEST(PrachTables, ReferencesAreTheConjugateSpectra) {
  const vectors::VectorFile file = vectors::VectorFile::open("sequences/zadoff_chu.vec");
  const vectors::Case& occasion = file["preambles/root100_zone14"];
  const std::span<const uint8_t> u = occasion["u"].array<uint8_t>();
  const std::span<const uint8_t> roots = file["roots"]["u"].array<uint8_t>();
  const std::span<const cf32> spectra = file["roots"]["y"].array<cf32>();
  const PrachTables tables = make_prach_tables(make_config({.root_sequence_index = 100}));
  ASSERT_EQ(tables.n_roots, 22);
  // |y|^2 = 139; 4 repetitions of 768 samples; the sum over 139 lines of full-scale elements is 1.
  const double scale = 1 / (std::sqrt(139.0) * 139 * 4 * 768 * 32'768);
  for (size_t root = 0; root < tables.n_roots; ++root) {
    const auto at = static_cast<size_t>(std::ranges::find(roots, u[3 * root]) - roots.begin());
    ASSERT_LT(at, roots.size());
    for (size_t k = 0; k < kPrachLength; ++k) {
      const std::complex<double> y(spectra[at * kPrachLength + k]);
      ASSERT_LT(std::abs(std::complex<double>(tables.reference[root][k]) / scale - std::conj(y)),
                2e-5)
          << root << " " << k;
    }
  }
}

TEST(PrachTables, UnsupportedConfigurationsAreFound) {
  const CellOptions options{.offset_to_carrier = 10, .freq_start_crb = 14, .n_fdm = 2};
  ASSERT_TRUE(is_valid_prach(make_config(options)));
  const std::pair<const char*, std::function<void(ConfigRequest&)>> changes[] = {
      {"format A1", [](ConfigRequest& c) { c.prach.format = kPrachFormatA1; }},
      {"format A2/B2", [](ConfigRequest& c) { c.prach.format = kPrachFormatA2B2; }},
      {"zeroCorrelationZoneConfig 16", [](ConfigRequest& c) { c.prach.zcz_config = 16; }},
      {"root 138", [](ConfigRequest& c) { c.prach.root_sequence_index = 138; }},
      {"restricted set", [](ConfigRequest& c) { c.prach.restricted_set = kRestrictedSetTypeA; }},
      {"15 kHz PRACH", [](ConfigRequest& c) { c.prach.scs_mu = 0; }},
      {"15 kHz carrier", [](ConfigRequest& c) { c.scs_mu = 0; }},
      {"no occasion", [](ConfigRequest& c) { c.prach.n_fdm = 0; }},
      {"three occasions", [](ConfigRequest& c) { c.prach.n_fdm = 3; }},
      {"below the carrier", [](ConfigRequest& c) { c.prach.freq_start_crb = 9; }},
      {"above the carrier", [](ConfigRequest& c) { c.prach.freq_start_crb = 10 + 51 - 23; }},
      {"FFT size", [](ConfigRequest& c) { c.fft_size = 512; }},
      {"carrier wider than the FFT", [](ConfigRequest& c) { c.carrier_n_rb = 65; }},
      {"no antenna", [](ConfigRequest& c) { c.n_rx = 0; }},
      {"nine antennas", [](ConfigRequest& c) { c.n_rx = 9; }},
  };
  for (const auto& [what, change] : changes) {
    ConfigRequest config = make_config(options);
    change(config);
    EXPECT_FALSE(is_valid_prach(config)) << what;
  }
  ConfigRequest last = make_config(options);
  last.prach.freq_start_crb = 10 + 51 - 24;  // the 24 RBs end where the carrier ends
  EXPECT_TRUE(is_valid_prach(last));
}

TEST(PrachTables, PdusOutsideTheSlotAreFound) {
  const PrachTables a2 = make_prach_tables(make_config({.n_fdm = 2}));
  const PrachPdu pdu = make_pdu(kPrachFormatA2);
  EXPECT_TRUE(is_valid(a2, pdu));
  EXPECT_TRUE(
      is_valid(a2, {.format = 5, .start_symbol = 10, .n_occasions_time = 1, .fd_occasion = 1}));
  EXPECT_TRUE(
      is_valid(a2, {.format = 5, .start_symbol = 2, .n_occasions_time = 3, .fd_occasion = 0}));
  EXPECT_FALSE(
      is_valid(a2, {.format = 5, .start_symbol = 11, .n_occasions_time = 1, .fd_occasion = 0}));
  EXPECT_FALSE(
      is_valid(a2, {.format = 5, .start_symbol = 3, .n_occasions_time = 3, .fd_occasion = 0}));
  EXPECT_FALSE(
      is_valid(a2, {.format = 5, .start_symbol = 9, .n_occasions_time = 0, .fd_occasion = 0}));
  EXPECT_FALSE(
      is_valid(a2, {.format = 5, .start_symbol = 9, .n_occasions_time = 1, .fd_occasion = 2}));
  EXPECT_FALSE(is_valid(a2, make_pdu(kPrachFormatB4)));
  const PrachTables b4 = make_prach_tables(make_config({.format = kPrachFormatB4}));
  EXPECT_TRUE(
      is_valid(b4, {.format = 8, .start_symbol = 2, .n_occasions_time = 1, .fd_occasion = 0}));
  EXPECT_FALSE(
      is_valid(b4, {.format = 8, .start_symbol = 3, .n_occasions_time = 1, .fd_occasion = 0}));
}

TEST(PrachTablesDeathTest, InvalidConfiguration) {
  ConfigRequest config = make_config({});
  config.prach.format = kPrachFormatC0;
  EXPECT_DEATH(static_cast<void>(make_prach_tables(config)), "is_valid_prach");
}

}  // namespace
}  // namespace gstack::phy
