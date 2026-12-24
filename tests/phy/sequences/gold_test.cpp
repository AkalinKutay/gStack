// The Gold sequence against the vectors of tests/reference, against sequences published by others
// and against the recurrences of the standard written out bit by bit.

#include "phy/sequences/gold.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <random>
#include <span>
#include <string_view>
#include <vector>

#include "common/rt/guard.h"
#include "tests/common/rt_guard/require.h"
#include "tests/phy/sequences/gold_reference.h"
#include "tests/vectors/io/vector_file.h"

// For the whole program, that is all files of this directory.
GSTACK_REQUIRE_RT_GUARD();

namespace gstack::phy {
namespace {

using vectors::VectorFile;

constexpr uint32_t kMaxInit = (uint32_t{1} << 31) - 1;
constexpr uint32_t kPeriod = (uint32_t{1} << 31) - 1;  // of x1 and of x2

uint32_t draw(std::mt19937& random, uint32_t limit) {
  return static_cast<uint32_t>(random() % limit);
}

// Buffers have exactly the bytes the bits need, so that ASan sees every access beyond them.
std::vector<uint8_t> bits_of(uint32_t c_init, uint32_t start, size_t n_bits) {
  std::vector<uint8_t> out((n_bits + 7) / 8, 0xFF);
  const rt::RtScope scope;
  gold_bits(c_init, start, n_bits, out.data());
  return out;
}

std::vector<uint8_t> pack(std::span<const uint8_t> bits) {
  std::vector<uint8_t> bytes((bits.size() + 7) / 8);
  for (size_t i = 0; i < bits.size(); ++i) {
    bytes[i / 8] = static_cast<uint8_t>(bytes[i / 8] | bits[i] << (7 - i % 8));
  }
  return bytes;
}

uint64_t word_of(uint32_t c_init, uint32_t start) {
  const rt::RtScope scope;
  return gold_word(c_init, start);
}

uint64_t pack_word(std::span<const uint8_t> bits) {
  uint64_t word = 0;
  for (size_t i = 0; i < bits.size(); ++i) {
    word |= uint64_t{bits[i]} << i;
  }
  return word;
}

TEST(Gold, ReferenceVectors) {
  const VectorFile file = VectorFile::open("sequences/gold.vec");
  ASSERT_EQ(file.cases().size(), 68);
  for (const auto& c : file.cases()) {
    const auto c_init = static_cast<uint32_t>(c["c_init"].integer());
    const auto start = static_cast<uint32_t>(c["start"].integer());
    const std::span<const uint8_t> expected = c["c"].packed_bits();
    const std::vector<uint8_t> bits = bits_of(c_init, start, c["c"].size());
    ASSERT_TRUE(std::equal(bits.begin(), bits.end(), expected.begin(), expected.end())) << c.name();

    const std::vector<uint8_t> first = c["c"].unpack_bits();
    const size_t known = std::min<size_t>(first.size(), 64);
    const uint64_t mask = ~uint64_t{0} >> (64 - known);
    EXPECT_EQ(word_of(c_init, start) & mask, pack_word(std::span(first).first(known))) << c.name();
  }
}

// PDSCH scrambling of RNTI 20001 and n_ID 41, the 100 bits of the reference example in Sionna
// v2.2.1, test/unit/nr/test_nr_utils.py, test_reference_sequence.
TEST(Gold, PublishedExample) {
  constexpr std::string_view kExpected =
      "0111100001010"
      "1110001110001"
      "1001110100111"
      "0100000111011"
      "0110001001001"
      "0000001110100"
      "1101110000010"
      "111111100";
  const std::vector<uint8_t> bits = bits_of((20001U << 15) + 41, 0, kExpected.size());
  for (size_t i = 0; i < kExpected.size(); ++i) {
    EXPECT_EQ(bits[i / 8] >> (7 - i % 8) & 1, kExpected[i] - '0') << i;
  }
}

// Every length of the first steps of the generator, all of its strides, the ends of its pieces.
TEST(Gold, EveryLength) {
  constexpr uint32_t kInit = 0x2B5A17C3;
  const std::vector<uint8_t> expected = gold_reference(kInit, 0, 125'000);
  std::vector<size_t> lengths;
  for (size_t n = 0; n <= 125'000; n += n < 2'600 ? 1 : 61) {
    lengths.push_back(n);
  }
  for (const size_t piece : {size_t{65'536}, size_t{114'688}}) {
    for (size_t n = piece - 270; n <= piece + 270; ++n) {
      lengths.push_back(n);
    }
  }
  lengths.push_back(expected.size());
  for (const size_t n : lengths) {
    ASSERT_EQ(bits_of(kInit, 0, n), pack(std::span(expected).first(n))) << n << " bits";
  }
}

TEST(Gold, EveryStart) {
  constexpr size_t kBits = 700;
  for (const uint32_t c_init : {uint32_t{0}, uint32_t{1}, uint32_t{1} << 30, kMaxInit}) {
    const std::vector<uint8_t> expected = gold_reference(c_init, 0, 9'000 + kBits);
    for (uint32_t start = 0; start < 9'000; ++start) {
      ASSERT_EQ(word_of(c_init, start), pack_word(std::span(expected).subspan(start, 64)))
          << "c_init " << c_init << " start " << start;
    }
    for (uint32_t start = 0; start < 9'000; start += 37) {
      ASSERT_EQ(bits_of(c_init, start, kBits), pack(std::span(expected).subspan(start, kBits)))
          << "c_init " << c_init << " start " << start;
    }
  }
}

TEST(Gold, RandomInitAndStart) {
  std::mt19937 random(1);
  for (int i = 0; i < 300; ++i) {
    const uint32_t c_init = draw(random, kMaxInit + 1);
    const uint32_t start = draw(random, 200'000);
    const size_t n_bits = 1 + draw(random, 3'000);
    ASSERT_EQ(bits_of(c_init, start, n_bits), pack(gold_reference(c_init, start, n_bits)))
        << "c_init " << c_init << " start " << start << " bits " << n_bits;
  }
}

// Both polynomials are primitive: c(n + 2^31 - 1) = c(n). This reaches the starts that are too far
// for the bit by bit reference.
TEST(Gold, FarStarts) {
  std::mt19937 random(2);
  for (int i = 0; i < 1'000; ++i) {
    const uint32_t c_init = draw(random, kMaxInit + 1);
    const uint32_t start = draw(random, 100'000);
    ASSERT_EQ(word_of(c_init, kPeriod + start), pack_word(gold_reference(c_init, start, 64)))
        << "c_init " << c_init << " start " << start;
  }
  for (const uint32_t start : {0U, 1U}) {
    EXPECT_EQ(word_of(kMaxInit, 2 * kPeriod + start), word_of(kMaxInit, start));
  }
  EXPECT_EQ(bits_of(5, kPeriod - 100, 300), [] {
    // The last 100 bits of a period and the first 200 of the next one.
    std::vector<uint8_t> bits(100);
    const std::vector<uint8_t> next = gold_reference(5, 0, 200);
    for (uint32_t k = 0; k < 100; ++k) {
      bits[k] = static_cast<uint8_t>(word_of(5, 2 * kPeriod - 100 + k) & 1);
    }
    bits.insert(bits.end(), next.begin(), next.end());
    return pack(bits);
  }());
}

TEST(Gold, Scramble) {
  std::mt19937 random(3);
  std::vector<size_t> lengths = {0, 20'000, 65'536, 65'537, 111'936, 120'001};
  for (size_t n = 1; n < 1'200; n += 7) {
    lengths.push_back(n);
  }
  for (const size_t n_bits : lengths) {
    const uint32_t c_init = draw(random, kMaxInit + 1);
    const uint32_t start = draw(random, 5'000);
    const size_t size = (n_bits + 7) / 8;
    for (const size_t offset : {size_t{0}, size_t{1}, size_t{31}}) {
      std::vector<uint8_t> buffer(offset + size);
      std::generate(buffer.begin(), buffer.end(), [&] { return static_cast<uint8_t>(random()); });
      std::vector<uint8_t> expected = buffer;
      const std::vector<uint8_t> c = bits_of(c_init, start, n_bits);
      for (size_t i = 0; i < size; ++i) {
        expected[offset + i] ^= c[i];  // 0 in the unused bits
      }
      {
        const rt::RtScope scope;
        gold_scramble(c_init, start, n_bits, buffer.data() + offset);
      }
      ASSERT_EQ(buffer, expected) << n_bits << " bits, offset " << offset;
    }
  }
}

// PUSCH scrambling, TS 38.211 V17.11.0 6.3.1.1: c_init = n_RNTI 2^15 + n_ID.
TEST(Gold, ScrambledPusch) {
  const VectorFile file = VectorFile::open("uplink/pusch.vec");
  size_t checked = 0;
  for (const auto& c : file.cases()) {
    if (c.find("g_ul_sch") == nullptr || c["g_ul_sch"].size() != c["scrambled"].size()) {
      continue;
    }
    const auto c_init =
        static_cast<uint32_t>((c["rnti"].integer() << 15) + c["data_scrambling_id"].integer());
    const std::span<const uint8_t> g = c["g_ul_sch"].packed_bits();
    std::vector<uint8_t> bits(g.begin(), g.end());
    gold_scramble(c_init, 0, c["g_ul_sch"].size(), bits.data());
    const std::span<const uint8_t> expected = c["scrambled"].packed_bits();
    EXPECT_TRUE(std::equal(bits.begin(), bits.end(), expected.begin(), expected.end())) << c.name();
    ++checked;
  }
  EXPECT_GE(checked, 30);
}

TEST(Gold, Qpsk) {
  std::mt19937 random(4);
  std::vector<size_t> lengths = {4'000, 32'768, 32'769, 60'000};
  for (size_t n = 0; n <= 700; ++n) {
    lengths.push_back(n);
  }
  for (const size_t length : lengths) {
    const uint32_t c_init = draw(random, kMaxInit + 1);
    const uint32_t first = draw(random, 4'000);
    const float amplitude = 0.25F + static_cast<float>(draw(random, 1'000)) / 100;
    std::vector<cf32> r(length);
    {
      const rt::RtScope scope;
      gold_qpsk(c_init, first, amplitude, r);
    }
    const std::vector<uint8_t> c = gold_reference(c_init, 2 * size_t{first}, 2 * length);
    const float part = amplitude * std::sqrt(0.5F);
    for (size_t m = 0; m < length; ++m) {
      ASSERT_FLOAT_EQ(r[m].real(), c[2 * m] == 0 ? part : -part) << length << " " << m;
      ASSERT_FLOAT_EQ(r[m].imag(), c[2 * m + 1] == 0 ? part : -part) << length << " " << m;
    }
  }
}

// 2 first does not fit into 32 bits: r(m) has the period 2^31 - 1 as well.
TEST(Gold, QpskFarStart) {
  std::vector<cf32> far(100);
  std::vector<cf32> near(100);
  gold_qpsk(77, kPeriod + 5, 1, far);
  gold_qpsk(77, 5, 1, near);
  EXPECT_EQ(far, near);
}

TEST(GoldDeathTest, InitBeyond31Bits) {
  EXPECT_DEATH(static_cast<void>(gold_word(kMaxInit + 1, 0)), "c_init");
}

}  // namespace
}  // namespace gstack::phy
