// Every kernel path against the definition in double precision, and bit by bit against the scalar
// path.

#include "phy/uplink/pucch_kernels.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <numbers>
#include <ostream>
#include <random>
#include <string>
#include <vector>

#include "common/rt/guard.h"
#include "tests/common/rt_guard/require.h"

GSTACK_REQUIRE_RT_GUARD();

namespace gstack::phy {

namespace detail {
void PrintTo(const PucchKernels* kernels, std::ostream* out) { *out << kernels->name; }
}  // namespace detail

namespace {

using detail::PucchKernels;
using cf64 = std::complex<double>;

class PucchKernelPath : public testing::TestWithParam<const PucchKernels*> {};
constexpr const auto path_name = [](const auto& info) { return std::string(info.param->name); };
INSTANTIATE_TEST_SUITE_P(Phy, PucchKernelPath, testing::ValuesIn(detail::runnable_pucch_kernels()),
                         path_name);

constexpr size_t kMaxRb = 16;
constexpr cf32 kUntouched{123, -321};

// Exactly n values, `offset` elements behind a cache line: ASan sees every access beyond them.
class Input {
 public:
  Input(std::mt19937_64& random, size_t n, size_t offset) : offset_(offset), values_(offset + n) {
    std::normal_distribution<float> normal;
    for (cf32& value : values_) {
      const float re = normal(random);
      value = {re, normal(random)};
    }
  }
  const cf32* data() const { return values_.data() + offset_; }
  cf32 operator[](size_t i) const { return values_.at(offset_ + i); }

 private:
  size_t offset_;
  AlignedVector<cf32> values_;
};

// Eight elements behind the output must keep their values.
class Output {
 public:
  Output(size_t n, size_t offset, cf32 value = kUntouched)
      : n_(n), offset_(offset), values_(offset + n + 8, kUntouched) {
    std::fill_n(values_.begin() + static_cast<std::ptrdiff_t>(offset), n, value);
  }
  cf32* data() { return values_.data() + offset_; }
  std::vector<cf32> take() const {
    for (size_t i = 0; i < 8; ++i) {
      EXPECT_EQ(values_[offset_ + n_ + i], kUntouched);
    }
    const auto begin = values_.begin() + static_cast<std::ptrdiff_t>(offset_);
    return {begin, begin + static_cast<std::ptrdiff_t>(n_)};
  }

 private:
  size_t n_, offset_;
  AlignedVector<cf32> values_;
};

void expect_near(const std::vector<cf32>& values, const std::vector<cf64>& expected, double bound) {
  ASSERT_EQ(values.size(), expected.size());
  for (size_t i = 0; i < values.size(); ++i) {
    EXPECT_LT(std::abs(cf64(values[i]) - expected[i]), bound) << i;
  }
}

void expect_same_bits(const std::vector<cf32>& a, const std::vector<cf32>& b) {
  ASSERT_EQ(a.size(), b.size());
  EXPECT_EQ(std::memcmp(a.data(), b.data(), a.size() * sizeof(cf32)), 0);
}

const PucchKernels& scalar() { return *detail::runnable_pucch_kernels()[0]; }

TEST_P(PucchKernelPath, Correlate) {
  std::mt19937_64 random(1);
  for (size_t offset = 0; offset < 8; ++offset) {
    const Input y(random, 12, offset);
    const Input r(random, 12, 7 - offset);
    std::vector<cf64> expected(12);
    for (size_t m = 0; m < 12; ++m) {
      for (size_t k = 0; k < 12; ++k) {
        const double angle = -2 * std::numbers::pi * static_cast<double>(k * m) / 12;
        expected[m] += cf64(y[k]) * std::conj(cf64(r[k])) * std::polar(1.0, angle);
      }
    }
    Output out(12, offset);
    Output reference(12, 0);
    scalar().correlate(y.data(), r.data(), reference.data());
    {
      const rt::RtScope scope;
      GetParam()->correlate(y.data(), r.data(), out.data());
    }
    expect_near(out.take(), expected, 2e-5);
    expect_same_bits(out.take(), reference.take());
  }
}

TEST_P(PucchKernelPath, MatchPilots) {
  std::mt19937_64 random(2);
  for (size_t n_rb = 1; n_rb <= kMaxRb; ++n_rb) {
    const size_t offset = n_rb % 8;
    const Input y(random, 12 * n_rb, offset);
    const Input r(random, 4 * n_rb, 7 - offset);
    std::vector<cf64> expected;
    for (size_t m = 0; m < 4 * n_rb; ++m) {
      expected.push_back(cf64(y[3 * m + 1]) * std::conj(cf64(r[m])));
    }
    Output out(4 * n_rb, offset);
    Output reference(4 * n_rb, 0);
    scalar().match_pilots(y.data(), r.data(), reference.data(), n_rb);
    {
      const rt::RtScope scope;
      GetParam()->match_pilots(y.data(), r.data(), out.data(), n_rb);
    }
    expect_near(out.take(), expected, 1e-5);
    expect_same_bits(out.take(), reference.take());
  }
}

TEST_P(PucchKernelPath, Combine) {
  std::mt19937_64 random(3);
  std::normal_distribution<float> normal;
  for (size_t n_out = 4; n_out <= 8 * kMaxRb; n_out += 4) {
    for (const size_t n_in : std::array<size_t, 5>{1, 4, 7, 16, 64}) {
      const size_t offset = n_out / 4 % 8;
      const Input in(random, n_in, offset);
      std::vector<float> matrix(n_in * n_out);
      std::generate(matrix.begin(), matrix.end(), [&] { return normal(random); });
      std::vector<cf64> expected(n_out);
      for (size_t i = 0; i < n_in; ++i) {
        for (size_t j = 0; j < n_out; ++j) {
          expected[j] += static_cast<double>(matrix[i * n_out + j]) * cf64(in[i]);
        }
      }
      Output out(n_out, 7 - offset);
      Output reference(n_out, 0);
      scalar().combine(matrix.data(), in.data(), n_in, reference.data(), n_out);
      {
        const rt::RtScope scope;
        GetParam()->combine(matrix.data(), in.data(), n_in, out.data(), n_out);
      }
      expect_near(out.take(), expected, 1e-4);
      expect_same_bits(out.take(), reference.take());
    }
  }
}

TEST_P(PucchKernelPath, AddMatchedData) {
  std::mt19937_64 random(4);
  for (size_t n_rb = 1; n_rb <= kMaxRb; ++n_rb) {
    const size_t offset = n_rb % 8;
    const Input y(random, 12 * n_rb, offset);
    const Input h(random, 8 * n_rb, 7 - offset);
    const cf32 start{0.5F, -2};
    std::vector<cf64> expected;
    for (size_t k = 0; k < 12 * n_rb; ++k) {
      if (k % 3 != 1) {
        expected.push_back(cf64(start) + cf64(y[k]) * std::conj(cf64(h[expected.size()])));
      }
    }
    Output out(8 * n_rb, offset, start);
    Output reference(8 * n_rb, 0, start);
    scalar().add_matched_data(y.data(), h.data(), reference.data(), n_rb);
    {
      const rt::RtScope scope;
      GetParam()->add_matched_data(y.data(), h.data(), out.data(), n_rb);
    }
    expect_near(out.take(), expected, 1e-5);
    expect_same_bits(out.take(), reference.take());
  }
}

TEST_P(PucchKernelPath, Multiply) {
  std::mt19937_64 random(8);
  for (size_t n = 4; n <= 4 * kMaxRb; n += 4) {
    const size_t offset = n / 4 % 8;
    const Input a(random, n, offset);
    const Input b(random, n, 7 - offset);
    std::vector<cf64> expected;
    for (size_t k = 0; k < n; ++k) {
      expected.push_back(cf64(a[k]) * cf64(b[k]));
    }
    Output out(n, offset);
    Output reference(n, 0);
    scalar().multiply(a.data(), b.data(), reference.data(), n);
    {
      const rt::RtScope scope;
      GetParam()->multiply(a.data(), b.data(), out.data(), n);
    }
    expect_near(out.take(), expected, 1e-5);
    expect_same_bits(out.take(), reference.take());
  }
}

TEST_P(PucchKernelPath, Rotate) {
  std::mt19937_64 random(6);
  for (size_t n = 4; n <= 12 * kMaxRb; n += 4) {
    const size_t offset = n / 4 % 8;
    const Input x(random, n, offset);
    const double angle = 0.01 * static_cast<double>(n) - 1;
    std::vector<cf64> expected;
    for (size_t k = 0; k < n; ++k) {
      expected.push_back(cf64(x[k]) * std::polar(1.0, 0.7 + angle * static_cast<double>(k)));
    }
    const cf32 first(std::polar(1.0, 0.7));
    const cf32 step(std::polar(1.0, angle));
    Output out(n, 7 - offset);
    Output reference(n, 0);
    scalar().rotate(x.data(), first, step, reference.data(), n);
    {
      const rt::RtScope scope;
      GetParam()->rotate(x.data(), first, step, out.data(), n);
    }
    // The rounding error of the step adds up.
    expect_near(out.take(), expected, 5e-5);
    expect_same_bits(out.take(), reference.take());
    std::copy_n(x.data(), n, out.data());
    GetParam()->rotate(out.data(), first, step, out.data(), n);
    expect_same_bits(out.take(), reference.take());
  }
}

TEST_P(PucchKernelPath, Energy) {
  std::mt19937_64 random(5);
  for (size_t n = 4; n <= 12 * kMaxRb; n += 4) {
    const Input x(random, n, n / 4 % 8);
    double energy = 0;
    for (size_t m = 0; m < n; ++m) {
      energy += std::norm(cf64(x[m]));
    }
    float sum = 0;
    {
      const rt::RtScope scope;
      sum = GetParam()->energy(x.data(), n);
    }
    EXPECT_NEAR(static_cast<double>(sum), energy, 1e-6 * energy);
    EXPECT_EQ(sum, scalar().energy(x.data(), n));
  }
}

TEST_P(PucchKernelPath, Autocorrelate) {
  std::mt19937_64 random(7);
  for (size_t n = 4; n <= 4 * kMaxRb; ++n) {
    const Input x(random, n, n % 8);
    for (size_t distance = 1; distance <= 3; ++distance) {
      cf64 expected{};
      for (size_t m = distance; m < n; ++m) {
        expected += cf64(x[m]) * std::conj(cf64(x[m - distance]));
      }
      cf32 sum{};
      {
        const rt::RtScope scope;
        sum = GetParam()->autocorrelate(x.data(), n, distance);
      }
      EXPECT_LT(std::abs(cf64(sum) - expected), 4e-6 * static_cast<double>(n));
      EXPECT_EQ(sum, scalar().autocorrelate(x.data(), n, distance));
    }
  }
}

}  // namespace
}  // namespace gstack::phy
