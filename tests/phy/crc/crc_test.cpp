// crc() on every path this CPU runs: against the reference vectors of tests/reference and against a
// long division written out bit by bit. The calls run inside an RtScope.

#include "phy/crc/crc.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <random>
#include <string>
#include <vector>

#include "common/rt/guard.h"
#include "common/simd/cpu.h"
#include "phy/crc/kernels.h"
#include "tests/common/rt_guard/require.h"
#include "tests/vectors/io/vector_file.h"

GSTACK_REQUIRE_RT_GUARD();

namespace gstack::phy {

namespace detail {
void PrintTo(const CrcKernels* kernels, std::ostream* out) { *out << kernels->name; }
}  // namespace detail

namespace {

using detail::CrcKernels;
using vectors::VectorFile;

constexpr CrcType kTypes[] = {CrcType::Crc24A, CrcType::Crc24B, CrcType::Crc24C,
                              CrcType::Crc16,  CrcType::Crc11,  CrcType::Crc6};
static_assert(std::size(kTypes) == kCrcTypeCount);

// D^length = low terms, D * D^(length - 1) = D^length; usable for constant tables.
static_assert(crc_shift(CrcType::Crc24A, 1, 24) == 0x864CFB);
static_assert(crc_shift(CrcType::Crc6, 0x20, 1) == 0x21);

class CrcPath : public testing::TestWithParam<const CrcKernels*> {
 protected:
  uint32_t run(CrcType type, const uint8_t* bits, size_t n_bits) const {
    const rt::RtScope scope;
    return detail::crc(*GetParam(), type, bits, n_bits);
  }
};
constexpr const auto path_name = [](const auto& info) { return std::string(info.param->name); };
INSTANTIATE_TEST_SUITE_P(Phy, CrcPath, testing::ValuesIn(detail::runnable_crc_kernels()),
                         path_name);

CrcType type_of(int64_t length, int64_t low_terms) {
  for (const CrcType type : kTypes) {
    const CrcPolynomial& p = kCrcPolynomials[static_cast<size_t>(type)];
    if (p.length == length && p.low_terms == low_terms) {
      return type;
    }
  }
  throw std::out_of_range("no such generator polynomial");
}

// Exactly as many bytes as the bits need, so that ASan sees every read beyond them.
std::vector<uint8_t> pack(const std::vector<uint8_t>& bits) {
  std::vector<uint8_t> bytes((bits.size() + 7) / 8);
  for (size_t i = 0; i < bits.size(); ++i) {
    bytes[i / 8] = static_cast<uint8_t>(bytes[i / 8] | bits[i] << (7 - i % 8));
  }
  return bytes;
}

std::vector<uint8_t> random_bits(std::mt19937_64& random, size_t size) {
  std::vector<uint8_t> bits(size);
  std::generate(bits.begin(), bits.end(), [&] { return static_cast<uint8_t>(random() & 1); });
  return bits;
}

// Remainder of a_0 D^(A+L-1) + ... + a_(A-1) D^L after every prefix of the sequence.
std::vector<uint32_t> divide(CrcType type, const std::vector<uint8_t>& bits) {
  const CrcPolynomial& p = kCrcPolynomials[static_cast<size_t>(type)];
  std::vector<uint32_t> remainders = {0};
  uint32_t rest = 0;
  for (const uint8_t bit : bits) {
    const uint32_t lead = (rest >> (p.length - 1) & 1U) ^ bit;
    rest = (rest << 1 & ((1U << p.length) - 1)) ^ (lead != 0 ? p.low_terms : 0);
    remainders.push_back(rest);
  }
  return remainders;
}

// Alignment, and the unused bits of the last byte, must not matter.
TEST_P(CrcPath, ReferenceVectors) {
  const VectorFile file = VectorFile::open("coding/crc.vec");
  ASSERT_EQ(file.cases().size(), 216);
  for (const auto& c : file.cases()) {
    const CrcType type = type_of(c["crc_length"].integer(), c["poly"].integer());
    const std::span<const uint8_t> packed = c["bits"].packed_bits();
    const size_t n_bits = c["bits"].size();
    for (const uint32_t unused_bits : {0x00U, 0xFFU}) {
      std::vector<uint8_t> bytes(packed.begin(), packed.end());
      if (n_bits % 8 != 0) {
        bytes[n_bits / 8] = static_cast<uint8_t>(bytes[n_bits / 8] | unused_bits >> (n_bits % 8));
      }
      for (size_t offset = 0; offset < kCacheLine; ++offset) {
        std::vector<uint8_t> buffer(offset);
        buffer.insert(buffer.end(), bytes.begin(), bytes.end());
        ASSERT_EQ(run(type, buffer.data() + offset, n_bits), c["crc"].integer())
            << c.name() << " offset " << offset;
      }
    }
  }
}

// PBCH, PDCCH and UCI blocks end in their parity bits; on the PDCCH, 24 ones go in front of the
// sequence (TS 38.212 V17.13.0 7.3.2).
TEST_P(CrcPath, PolarBlocksOfTheVectors) {
  const VectorFile file = VectorFile::open("coding/polar.vec");
  size_t blocks[25] = {};
  for (const auto& c : file.cases()) {
    if (c.find("crc_length") == nullptr || c["crc_length"].integer() == 0) {
      continue;
    }
    const auto length = static_cast<size_t>(c["crc_length"].integer());
    const CrcType type = length == 24   ? CrcType::Crc24C
                         : length == 11 ? CrcType::Crc11
                                        : CrcType::Crc6;
    std::vector<uint8_t> bits = c["c"].unpack_bits();
    if (c.name().starts_with("pdcch/")) {
      bits.insert(bits.begin(), 24, uint8_t{1});
    }
    EXPECT_EQ(run(type, pack(bits).data(), bits.size()), 0) << c.name();

    uint32_t parity = 0;
    for (size_t i = bits.size() - length; i < bits.size(); ++i) {
      parity = parity << 1 | bits[i];
    }
    bits.resize(bits.size() - length);
    EXPECT_EQ(run(type, pack(bits).data(), bits.size()), parity) << c.name();
    ++blocks[length];
  }
  EXPECT_GT(blocks[24], 0);
  EXPECT_GT(blocks[11], 0);
  EXPECT_GT(blocks[6], 0);
}

// Every length across several rounds of the widest loop, bit by bit.
TEST_P(CrcPath, EveryLengthEqualsLongDivision) {
  std::mt19937_64 random(1);
  const std::vector<uint8_t> bits = random_bits(random, 3300);
  const std::vector<uint8_t> packed = pack(bits);
  for (const CrcType type : kTypes) {
    const std::vector<uint32_t> expected = divide(type, bits);
    for (size_t n = 0; n <= bits.size(); ++n) {
      const std::vector<uint8_t> exact(packed.begin(),
                                       packed.begin() + static_cast<ptrdiff_t>((n + 7) / 8));
      ASSERT_EQ(run(type, exact.data(), n), expected[n])
          << crc_length(type) << " parity bits, " << n << " bits";
    }
  }
}

// Code blocks and transport blocks up to the largest one of 40 MHz with its CRC (phy.md 6.1).
TEST_P(CrcPath, LongBlocksEqualLongDivision) {
  std::mt19937_64 random(2);
  const std::vector<uint8_t> bits = random_bits(random, size_t{14084} * 8);
  const std::vector<uint8_t> packed = pack(bits);
  for (const CrcType type : kTypes) {
    const std::vector<uint32_t> expected = divide(type, bits);
    for (size_t n = bits.size(); n > 3300; n -= std::min<size_t>(n, 1 + random() % 400)) {
      ASSERT_EQ(run(type, packed.data(), n), expected[n])
          << crc_length(type) << " parity bits, " << n << " bits";
    }
  }
}

// Every folding constant takes part in the result of single bits: D^(n + length) for a one that n
// zeros follow. This is also the rule by which CudaL1 adds up the parts of a block.
TEST_P(CrcPath, SingleBitsAndSplitBlocks) {
  std::mt19937_64 random(3);
  constexpr size_t kBytes = 420;
  for (const CrcType type : kTypes) {
    uint32_t expected = crc_shift(type, 1, crc_length(type));
    for (size_t n = 0; n < kBytes * 8; ++n) {
      std::vector<uint8_t> one(kBytes);
      const size_t at = kBytes * 8 - 1 - n;
      one[at / 8] = static_cast<uint8_t>(0x80U >> (at % 8));
      ASSERT_EQ(run(type, one.data(), kBytes * 8), expected) << n << " zeros behind";
      expected = crc_shift(type, expected, 1);
    }
    const std::vector<uint8_t> whole = pack(random_bits(random, kBytes * 8));
    for (size_t split = 0; split <= kBytes; ++split) {
      const uint32_t front = run(type, whole.data(), split * 8);
      const uint32_t back = run(type, whole.data() + split, (kBytes - split) * 8);
      ASSERT_EQ(crc_shift(type, front, (kBytes - split) * 8) ^ back,
                run(type, whole.data(), kBytes * 8));
    }
  }
}

// All paths give the same result, so a fall back to the scalar one would only show in the run time.
TEST(Crc, UsesTheFastestPath) {
  EXPECT_EQ(&detail::crc_kernels(), detail::runnable_crc_kernels().back());
  if (simd::cpu().vpclmul) {
    EXPECT_STREQ(detail::crc_kernels().name, "vpclmul");
  }
  std::mt19937_64 random(4);
  const std::vector<uint8_t> packed = pack(random_bits(random, 8448));
  for (const CrcType type : kTypes) {
    const rt::RtScope scope;
    EXPECT_EQ(crc(type, packed.data(), 8424),
              detail::crc(detail::crc_kernels(), type, packed.data(), 8424));
  }
}

}  // namespace
}  // namespace gstack::phy
