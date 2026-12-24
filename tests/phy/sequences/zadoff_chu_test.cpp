#include "phy/sequences/zadoff_chu.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <complex>
#include <numbers>
#include <span>
#include <string>

#include "tests/vectors/io/vector_file.h"

namespace gstack::phy {
namespace {

using vectors::VectorFile;
using Samples = std::array<cf32, kPrachLength>;

float largest_difference(const Samples& a, std::span<const cf32> b) {
  float largest = 0;
  for (size_t n = 0; n < a.size(); ++n) {
    largest = std::max(largest, std::abs(a[n] - b[n]));
  }
  return largest;
}

// The sum of TS 38.211 V17.11.0 6.3.3.1 as it stands.
Samples dft(const Samples& x) {
  Samples y;
  for (size_t n = 0; n < y.size(); ++n) {
    std::complex<double> sum;
    for (size_t m = 0; m < x.size(); ++m) {
      const double angle = -2 * std::numbers::pi * static_cast<double>(m * n % x.size()) /
                           static_cast<double>(x.size());
      sum += std::complex<double>(x[m]) * std::polar(1.0, angle);
    }
    y[n] = cf32(sum);
  }
  return y;
}

TEST(ZadoffChu, Tables) {
  const VectorFile file = VectorFile::open("sequences/zadoff_chu.vec");
  const std::span<const uint8_t> roots = file["tables"]["root"].array<uint8_t>();
  ASSERT_EQ(roots.size(), 138);
  for (uint32_t i = 0; i < roots.size(); ++i) {
    EXPECT_EQ(prach_root(i), roots[i]) << i;
  }
  EXPECT_TRUE(std::ranges::equal(kPrachShiftStep, file["tables"]["n_cs"].array<uint8_t>()));
}

TEST(ZadoffChu, SpectrumOfEveryRoot) {
  const VectorFile file = VectorFile::open("sequences/zadoff_chu.vec");
  const std::span<const uint8_t> roots = file["roots"]["u"].array<uint8_t>();
  const std::span<const cf32> expected = file["roots"]["y"].array<cf32>();
  ASSERT_EQ(roots.size(), 138);
  for (size_t i = 0; i < roots.size(); ++i) {
    const Samples y = prach_spectrum({.root = roots[i], .cyclic_shift = 0});
    EXPECT_LT(largest_difference(y, expected.subspan(i * kPrachLength, kPrachLength)), 1e-5F)
        << +roots[i];
  }
}

TEST(ZadoffChu, ShiftedSequences) {
  const VectorFile file = VectorFile::open("sequences/zadoff_chu.vec");
  size_t checked = 0;
  for (const auto& c : file.cases()) {
    if (!c.name().starts_with("shifted/")) {
      continue;
    }
    const PrachPreamble preamble{.root = static_cast<uint8_t>(c["u"].integer()),
                                 .cyclic_shift = static_cast<uint8_t>(c["c_v"].integer())};
    EXPECT_LT(largest_difference(prach_sequence(preamble), c["x"].array<cf32>()), 1e-6F)
        << c.name();
    EXPECT_LT(largest_difference(prach_spectrum(preamble), c["y"].array<cf32>()), 1e-5F)
        << c.name();
    ++checked;
  }
  EXPECT_EQ(checked, 5);
}

TEST(ZadoffChu, SpectrumIsTheDft) {
  for (uint32_t root = 1; root < kPrachLength; ++root) {
    const PrachPreamble preamble{.root = static_cast<uint8_t>(root),
                                 .cyclic_shift = static_cast<uint8_t>(root * 5 % kPrachLength)};
    EXPECT_LT(largest_difference(prach_spectrum(preamble), dft(prach_sequence(preamble))), 1e-5F)
        << root;
  }
}

TEST(ZadoffChu, PreamblesOfAnOccasion) {
  const VectorFile file = VectorFile::open("sequences/zadoff_chu.vec");
  size_t checked = 0;
  for (const auto& c : file.cases()) {
    if (!c.name().starts_with("preambles/")) {
      continue;
    }
    const std::span<const uint8_t> roots = c["u"].array<uint8_t>();
    const std::span<const uint8_t> shifts = c["c_v"].array<uint8_t>();
    ASSERT_EQ(roots.size(), kPrachPreambles);
    for (uint32_t i = 0; i < kPrachPreambles; ++i) {
      const PrachPreamble preamble =
          prach_preamble(static_cast<uint32_t>(c["root_sequence_index"].integer()),
                         static_cast<uint32_t>(c["zero_correlation_zone"].integer()), i);
      EXPECT_EQ(preamble, (PrachPreamble{.root = roots[i], .cyclic_shift = shifts[i]}))
          << c.name() << " " << i;
    }
    ++checked;
  }
  EXPECT_EQ(checked, 8);
}

// The same for the occasions of the PRACH vectors, which come from another reference.
TEST(ZadoffChu, PreamblesOfThePrachVectors) {
  const VectorFile file = VectorFile::open("uplink/prach.vec");
  size_t checked = 0;
  for (const auto& c : file.cases()) {
    if (c.find("preamble_index") == nullptr) {
      continue;
    }
    const PrachPreamble preamble =
        prach_preamble(static_cast<uint32_t>(c["root_sequence_index"].integer()),
                       static_cast<uint32_t>(c["zcz_config"].integer()),
                       static_cast<uint32_t>(c["preamble_index"].integer()));
    EXPECT_EQ(preamble.root, c["u"].integer()) << c.name();
    EXPECT_EQ(preamble.cyclic_shift, c["c_v"].integer()) << c.name();
    ++checked;
  }
  EXPECT_GT(checked, 0);
}

TEST(ZadoffChuDeathTest, NoSuchPreamble) {
  EXPECT_DEATH(static_cast<void>(prach_preamble(138, 0, 0)), "root_sequence_index");
  EXPECT_DEATH(static_cast<void>(prach_preamble(0, 16, 0)), "zero_correlation_zone < 16");
  EXPECT_DEATH(static_cast<void>(prach_preamble(0, 0, 64)), "preamble_index");
}

}  // namespace
}  // namespace gstack::phy
