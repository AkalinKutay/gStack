// Codes for up to 11 bits: encoder against the vectors of tests/reference, decoder against an
// exhaustive search over the reference codewords, the paths of GSTACK_SIMD against each other.

#include "phy/polar/short_block.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <initializer_list>
#include <random>
#include <string>
#include <vector>

#include "common/rt/guard.h"
#include "phy/polar/short_block_kernels.h"
#include "tests/phy/polar/polar_test_util.h"

namespace gstack::phy {

namespace detail {
void PrintTo(const ShortBlockKernels* kernels, std::ostream* out) { *out << kernels->name; }
}  // namespace detail

namespace {

using detail::ShortBlockKernels;
using test::Bits;
using vectors::VectorFile;

// Row w of the reference holds the codeword of c_k = bit k of w; here c_0 is the highest bit.
uint32_t reversed(uint32_t value, size_t k) {
  uint32_t result = 0;
  for (size_t i = 0; i < k; ++i) {
    result = result << 1 | (value >> i & 1);
  }
  return result;
}

uint32_t value_of(const Bits& bits) {
  uint32_t value = 0;
  for (const uint8_t bit : bits) {
    value = value << 1 | bit;
  }
  return value;
}

TEST(ShortBlockEncoder, EqualsTheReference) {
  const auto file = VectorFile::open("coding/small_block.vec");
  size_t codewords = 0;
  size_t matched = 0;
  size_t placeholders = 0;
  for (const auto& c : file.cases()) {
    SCOPED_TRACE(c.name());
    const auto k = static_cast<size_t>(c["k"].integer());
    if (k <= 2) {
      const auto qm = static_cast<size_t>(c["qm"].integer());
      const auto expected = c["d"].array<uint8_t>();
      const size_t n = c["d"].shape()[1];
      for (uint32_t w = 0; w < 1U << k; ++w) {
        std::vector<uint8_t> d(24);
        ASSERT_EQ(encode_one_or_two_bits(reversed(w, k), k, qm, d.data()), n);
        d.resize(n);
        EXPECT_EQ(d, std::vector<uint8_t>(expected.begin() + static_cast<ptrdiff_t>(w * n),
                                          expected.begin() + static_cast<ptrdiff_t>((w + 1) * n)));
        ++placeholders;
      }
    } else if (c.find("e") == nullptr) {
      const auto expected = c["d"].packed_bits();
      for (uint32_t w = 0; w < 1U << k; ++w) {
        std::vector<uint8_t> f(4, 0xA5);
        short_block_encode(reversed(w, k), k, 32, f.data());
        ASSERT_TRUE(std::equal(f.begin(), f.end(), &expected[size_t{w} * 4])) << w;
        ++codewords;
      }
    } else {
      const auto e = static_cast<size_t>(c["e"].integer());
      std::vector<uint8_t> f((e + 7) / 8, 0xA5);
      short_block_encode(value_of(c["c"].unpack_bits()), k, e, f.data());
      EXPECT_EQ(f, test::pack(c["f"].unpack_bits()));
      ++matched;
    }
  }
  EXPECT_EQ(codewords, 4088U);  // 2^3 + ... + 2^11
  EXPECT_EQ(matched, 54U);
  EXPECT_EQ(placeholders, 30U);
}

class ShortBlock : public testing::TestWithParam<const ShortBlockKernels*> {
 protected:
  static ShortBlockResult decode(const std::vector<int8_t>& llr, size_t k) {
    const rt::RtScope scope;
    return detail::short_block_decode(*GetParam(), llr, k);
  }
};
constexpr const auto path_name = [](const auto& info) { return std::string(info.param->name); };
INSTANTIATE_TEST_SUITE_P(Phy, ShortBlock, testing::ValuesIn(detail::runnable_short_block_kernels()),
                         path_name);

// Every LLR vector gets the codeword with the largest correlation, found here by trying all.
TEST_P(ShortBlock, FindsTheMostLikelyCodeword) {
  const auto file = VectorFile::open("coding/small_block.vec");
  std::mt19937_64 random(1);
  for (size_t k = 3; k <= 11; ++k) {
    const Bits d = file["k" + std::to_string(k) + "/all"]["d"].unpack_bits();
    for (const size_t e : std::initializer_list<size_t>{16, 23, 32, 48, 60, 64, 100, 256}) {
      for (int block = 0; block < 60; ++block) {
        SCOPED_TRACE(testing::Message() << "K " << k << " E " << e << " block " << block);
        // Codewords in noise, noise alone, and small values with many ties.
        const auto word = static_cast<uint32_t>(random() % (1U << k));
        const int amplitude = block % 3 == 0 ? 20 : 0;
        const uint64_t range = block % 3 == 2 ? 3 : 127;
        std::vector<int8_t> llr(e);
        std::vector<int32_t> sums(32);
        for (size_t i = 0; i < e; ++i) {
          const int sent = d[size_t{word} * 32 + i % 32] != 0 ? -amplitude : amplitude;
          const int noise = static_cast<int>(random() % range) - static_cast<int>(range / 2);
          llr[i] = static_cast<int8_t>(sent + noise);
          sums[i % 32] += llr[i];
        }
        int64_t energy = 0;
        for (const int32_t sum : sums) {
          energy += int64_t{sum} * sum;
        }
        int32_t best = -1;
        std::vector<int32_t> correlations(size_t{1} << k);
        for (uint32_t w = 0; w < 1U << k; ++w) {
          int32_t correlation = 0;
          for (size_t i = 0; i < 32; ++i) {
            correlation += d[size_t{w} * 32 + i] != 0 ? -sums[i] : sums[i];
          }
          correlations[reversed(w, k)] = correlation;
          best = std::max(best, correlation);
        }
        const ShortBlockResult result = decode(llr, k);
        ASSERT_LT(result.c, correlations.size());
        ASSERT_EQ(correlations[result.c], best);
        ASSERT_NEAR(result.correlation, best / std::sqrt(32.0 * static_cast<double>(energy)), 1e-5);
      }
    }
  }
}

TEST_P(ShortBlock, DecodesEveryCodeword) {
  const auto file = VectorFile::open("coding/small_block.vec");
  for (size_t k = 3; k <= 11; ++k) {
    const Bits d = file["k" + std::to_string(k) + "/all"]["d"].unpack_bits();
    // 256 repetitions of the largest LLR leave no room in 16 bits for the sum over a codeword.
    for (const size_t e : {size_t{32}, size_t{8192}}) {
      for (uint32_t w = 0; w < 1U << k; w += e == 32 ? 1 : 37) {
        std::vector<int8_t> llr(e);
        for (size_t i = 0; i < e; ++i) {
          llr[i] = static_cast<int8_t>(d[size_t{w} * 32 + i % 32] != 0 ? -127 : 127);
        }
        const ShortBlockResult result = decode(llr, k);
        ASSERT_EQ(result.c, reversed(w, k)) << "K " << k << " E " << e;
        ASSERT_NEAR(result.correlation, 1.0F, 1e-6F);
      }
    }
  }
}

TEST_P(ShortBlock, AgreesWithTheScalarPath) {
  const ShortBlockKernels& reference = *detail::runnable_short_block_kernels()[0];
  std::mt19937_64 random(2);
  for (int repetition = 0; repetition < 3000; ++repetition) {
    // Small ranges give ties, whose order is part of the contract.
    const uint64_t range = repetition % 3 == 0 ? 3 : repetition % 3 == 1 ? 41 : 2047;
    detail::ShortBlockInput input;
    for (int16_t& value : input.llr) {
      value = static_cast<int16_t>(static_cast<int64_t>(random() % range) -
                                   static_cast<int64_t>(range / 2));
    }
    const uint32_t n_walsh = repetition % 4 == 0 ? 4U << (random() % 4) : 32U;
    const uint32_t n_masks = n_walsh < 32 ? 1U : 1U << (random() % 6);
    const detail::ShortBlockPeak peak = GetParam()->find_peak(input, n_masks, n_walsh);
    const detail::ShortBlockPeak expected = reference.find_peak(input, n_masks, n_walsh);
    ASSERT_EQ(peak.value, expected.value);
    ASSERT_EQ(peak.mask, expected.mask);
    ASSERT_EQ(peak.walsh, expected.walsh);
  }
}

TEST_P(ShortBlock, ReportsNoCorrelationWithoutEnergy) {
  const ShortBlockResult result = decode(std::vector<int8_t>(64), 7);
  EXPECT_EQ(result.c, 0U);
  EXPECT_EQ(result.correlation, 0.0F);
}

TEST(ShortBlockDecoder, FindsOneAndTwoBits) {
  const auto file = VectorFile::open("coding/small_block.vec");
  std::mt19937_64 random(3);
  for (const size_t k : {size_t{1}, size_t{2}}) {
    for (const size_t qm : {size_t{1}, size_t{2}, size_t{4}, size_t{6}, size_t{8}}) {
      const auto& c = file["k" + std::to_string(k) + "/qm" + std::to_string(qm)];
      const auto d = c["d"].array<uint8_t>();
      const size_t n = c["d"].shape()[1];
      for (int block = 0; block < 200; ++block) {
        SCOPED_TRACE(testing::Message() << "K " << k << " Q_m " << qm << " block " << block);
        // Any LLRs, so that the three sums of two bits differ; the last repetition is cut.
        std::vector<int8_t> llr(4 * n - qm / 2);
        for (int8_t& value : llr) {
          value = static_cast<int8_t>(static_cast<int>(random() % 255) - 127);
        }
        int64_t energy = 0;
        int64_t used = 0;
        for (size_t i = 0; i < llr.size(); ++i) {
          if (d[i % n] != kPlaceholderX) {
            energy += int64_t{llr[i]} * llr[i];
            ++used;
          }
        }
        std::vector<int32_t> correlations(size_t{1} << k);
        for (uint32_t w = 0; w < 1U << k; ++w) {
          for (size_t i = 0; i < llr.size(); ++i) {
            // A placeholder y has the sign of c_0 after descrambling, x carries nothing.
            const uint8_t value = d[w * n + i % n];
            const uint8_t bit = value == kPlaceholderY ? d[w * n] : value;
            if (value != kPlaceholderX) {
              correlations[reversed(w, k)] += bit != 0 ? -llr[i] : llr[i];
            }
          }
        }
        const ShortBlockResult result = [&] {
          const rt::RtScope scope;
          return decode_one_or_two_bits(llr, k, qm);
        }();
        ASSERT_LT(result.c, correlations.size());
        const int32_t best = *std::max_element(correlations.begin(), correlations.end());
        EXPECT_EQ(correlations[result.c], best);
        EXPECT_NEAR(result.correlation, best / std::sqrt(static_cast<double>(used * energy)), 1e-5);
      }
    }
  }
}

// The correlation of one or two bits must tell a signal from noise: the sums over the repetitions
// alone would not, for one bit they always give 1.
TEST(ShortBlockDecoder, TellsOneAndTwoBitsFromNoise) {
  std::mt19937_64 random(4);
  for (const size_t k : {size_t{1}, size_t{2}}) {
    for (const uint32_t c : {0U, 1U}) {
      std::vector<uint8_t> d(6);
      ASSERT_EQ(encode_one_or_two_bits(c, k, 2, d.data()), k == 1 ? 2U : 6U);
      std::vector<int8_t> llr(120);
      for (size_t i = 0; i < llr.size(); ++i) {
        const uint8_t bit = k == 1 ? d[0] : d[i % 6];
        llr[i] = static_cast<int8_t>(bit != 0 ? -30 : 30);
      }
      const ShortBlockResult clean = decode_one_or_two_bits(llr, k, 2);
      EXPECT_EQ(clean.c, c);
      EXPECT_NEAR(clean.correlation, 1.0F, 1e-6F);
    }
    // For 120 independent LLRs every correlation has a standard deviation of 1 / sqrt(120) = 0.09.
    for (int block = 0; block < 200; ++block) {
      std::vector<int8_t> noise(120);
      for (int8_t& value : noise) {
        value = static_cast<int8_t>(static_cast<int>(random() % 255) - 127);
      }
      EXPECT_LT(decode_one_or_two_bits(noise, k, 2).correlation, 0.5F);
    }
    const ShortBlockResult nothing = decode_one_or_two_bits(std::vector<int8_t>(120), k, 2);
    EXPECT_EQ(nothing.c, 0U);
    EXPECT_EQ(nothing.correlation, 0.0F);
  }
}

}  // namespace
}  // namespace gstack::phy
