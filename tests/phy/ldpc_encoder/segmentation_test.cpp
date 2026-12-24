// segment() and code_block() against the vectors of tests/reference and against the formulas of
// TS 38.212 V17.13.0 5.2.2 and 5.4.2.1 for every transport block size.

#include "phy/ldpc/segmentation.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <random>
#include <vector>

#include "common/rt/guard.h"
#include "phy/common/limits.h"
#include "tests/phy/ldpc_encoder/ldpc_test_util.h"
#include "tests/vectors/io/vector_file.h"

namespace gstack::phy {
namespace {

using test::Bits;
using vectors::VectorFile;

static_assert(tb_crc_type(3824) == CrcType::Crc16 && tb_crc_type(3832) == CrcType::Crc24A);

// The limits of 7.2.2: A = 292, A = 3824 with R = 0.67, R = 0.25.
static_assert(select_base_graph(288, 9480) == 2 && select_base_graph(292, 9480) == 2);
static_assert(select_base_graph(296, 6861) == 1 && select_base_graph(296, 6860) == 2);
static_assert(select_base_graph(3824, 6861) == 1 && select_base_graph(3824, 6860) == 2);
static_assert(select_base_graph(3832, 6860) == 1);
static_assert(select_base_graph(3832, 2561) == 1 && select_base_graph(3832, 2560) == 2);
static_assert(select_base_graph(100000, 1200) == 2);

std::optional<LdpcSegmentation> run_segment(uint8_t base_graph, uint32_t tb_bytes,
                                            uint32_t tbs_lbrm_bytes) {
  const rt::RtScope scope;
  return segment(base_graph, tb_bytes, tbs_lbrm_bytes);
}

// Remainder of 5.1 bit by bit.
Bits parity_bits(CrcType type, const Bits& bits) {
  const CrcPolynomial& p = kCrcPolynomials[static_cast<size_t>(type)];
  uint32_t rest = 0;
  for (const uint8_t bit : bits) {
    const uint32_t lead = (rest >> (p.length - 1) & 1U) ^ bit;
    rest = (rest << 1 & ((1U << p.length) - 1)) ^ (lead != 0 ? p.low_terms : 0);
  }
  Bits parity;
  for (uint32_t i = p.length; i-- > 0;) {
    parity.push_back(static_cast<uint8_t>(rest >> i & 1));
  }
  return parity;
}

uint32_t to_value(const Bits& bits) {
  uint32_t value = 0;
  for (const uint8_t bit : bits) {
    value = value << 1 | bit;
  }
  return value;
}

TEST(LdpcSegmentation, ReferenceVectors) {
  const VectorFile file = VectorFile::open("coding/shared_channel.vec");
  ASSERT_EQ(file.cases().size(), 39);
  size_t segmented = 0;
  for (const auto& c : file.cases()) {
    SCOPED_TRACE(c.name());
    const auto value = [&c](const char* name) { return static_cast<uint32_t>(c[name].integer()); };
    const uint32_t tb_bits = value("tb_bits");
    const uint8_t base_graph =
        select_base_graph(tb_bits, static_cast<uint32_t>(c["rate_x1024"].real() * 10));
    EXPECT_EQ(base_graph, value("base_graph"));
    const auto s = run_segment(base_graph, tb_bits / 8, value("tbs_lbrm") / 8);
    ASSERT_TRUE(s.has_value());
    EXPECT_EQ(s->tb_bits, tb_bits);
    EXPECT_EQ(s->base_graph, base_graph);
    EXPECT_EQ(s->n_blocks, value("code_blocks"));
    EXPECT_EQ(s->lifting_size, value("z"));
    EXPECT_EQ(s->info_bits, value("k_prime"));
    EXPECT_EQ(s->filler_bits, value("filler"));
    EXPECT_EQ(s->n_cb, value("n_cb"));
    segmented += s->n_blocks > 1 ? size_t{1} : size_t{0};
  }
  EXPECT_GT(segmented, 10);
}

TEST(LdpcSegmentation, EveryTransportBlockSize) {
  const std::vector<uint16_t> sizes = test::lifting_sizes();
  ASSERT_EQ(sizes.size(), 51);
  size_t valid = 0;
  for (const uint32_t base_graph : {1U, 2U}) {
    const uint32_t largest = base_graph == 1 ? 8448 : 3840;
    for (uint32_t tb_bytes = 1; tb_bytes <= 17 * 8448 / 8; ++tb_bytes) {
      const uint32_t a = 8 * tb_bytes;
      const uint32_t b = a + (a > 3824 ? 24 : 16);
      const uint32_t c = b <= largest ? 1 : (b + largest - 25) / (largest - 24);
      const auto s = run_segment(static_cast<uint8_t>(base_graph), tb_bytes, 0);
      if (c > 16 || b % c != 0) {
        ASSERT_FALSE(s.has_value()) << "BG" << base_graph << ", " << a << " bits";
        continue;
      }
      ASSERT_TRUE(s.has_value()) << "BG" << base_graph << ", " << a << " bits";
      const uint32_t k_prime = c == 1 ? b : b / c + 24;
      const uint32_t k_b = base_graph == 1 ? 22 : b > 640 ? 10 : b > 560 ? 9 : b > 192 ? 8 : 6;
      const uint32_t z = *std::find_if(sizes.begin(), sizes.end(),
                                       [&](uint32_t size) { return k_b * size >= k_prime; });
      ASSERT_EQ(s->tb_bits, a);
      ASSERT_EQ(s->base_graph, base_graph);
      ASSERT_EQ(s->n_blocks, c);
      ASSERT_EQ(s->info_bits, k_prime) << a;
      ASSERT_EQ(s->lifting_size, z) << a;
      ASSERT_EQ(s->filler_bits, (base_graph == 1 ? 22 : 10) * z - k_prime) << a;
      ASSERT_EQ(s->n_cb, (base_graph == 1 ? 66 : 50) * z) << a;
      ASSERT_EQ(s->out_bits, b / c) << a;
      ASSERT_EQ(s->crc, c > 1 ? CbCrc::Crc24B : a > 3824 ? CbCrc::Crc24A : CbCrc::Crc16);
      ++valid;
    }
  }
  EXPECT_GT(valid, 3000);
}

TEST(LdpcSegmentation, LimitedBuffer) {
  // 256QAM on 106 PRBs, one layer: TBS_LBRM = 122976 (phy.md 4.1); C = 13.
  auto s = run_segment(1, 104496 / 8, 122976 / 8);
  ASSERT_TRUE(s.has_value());
  EXPECT_EQ(s->n_blocks, 13);
  EXPECT_EQ(s->n_cb, 14189);  // floor(122976 * 3 / 26)
  // N_ref beyond N leaves the whole buffer; the product must not wrap.
  EXPECT_EQ(run_segment(1, 1000, 1'000'000)->n_cb, 66 * run_segment(1, 1000, 0)->lifting_size);
  EXPECT_EQ(run_segment(1, 1000, ~0U)->n_cb, 66 * run_segment(1, 1000, 0)->lifting_size);
}

TEST(LdpcSegmentation, RejectsWhatIsNoCode) {
  EXPECT_FALSE(run_segment(0, 100, 0).has_value());
  EXPECT_FALSE(run_segment(3, 100, 0).has_value());
  EXPECT_FALSE(run_segment(1, 0, 0).has_value());
  EXPECT_FALSE(run_segment(1, ~0U, 0).has_value());
  EXPECT_FALSE(run_segment(1, 1U << 29, 0).has_value());  // 2^32 bits
  // 16 code blocks of 8424 bits are the most, 17 of 7936 are too many.
  EXPECT_TRUE(run_segment(1, 16 * 1053 - 3, 0).has_value());
  EXPECT_FALSE(run_segment(1, 17 * 992 - 3, 0).has_value());
  // N_cb = 24 * 384 = 9216 is the least that holds the core parity bits.
  EXPECT_TRUE(run_segment(1, 8424 / 8, 9216 * 2 / 3 / 8).has_value());
  EXPECT_FALSE(run_segment(1, 8424 / 8, 9216 * 2 / 3 / 8 - 1).has_value());
}

// c_r of 5.2.2 bit by bit; the buffer of the TB ends with its last byte.
TEST(LdpcSegmentation, CodeBlocksHoldTheTransportBlockAndTheirCrc) {
  std::mt19937_64 random(3);
  struct Size {
    uint8_t base_graph;
    uint32_t tb_bytes;
  };
  for (const Size size :
       {Size{2, 3}, Size{2, 13}, Size{2, 478}, Size{1, 478}, Size{1, 481}, Size{1, 1053},
        Size{2, 593}, Size{1, 1057}, Size{1, 13062}, Size{1, 14081}, Size{1, 16 * 1053 - 3}}) {
    SCOPED_TRACE(size.tb_bytes);
    const auto s = run_segment(size.base_graph, size.tb_bytes, 0);
    ASSERT_TRUE(s.has_value());
    const Bits tb = test::random_bits(random, s->tb_bits);
    const std::vector<uint8_t> packed = test::pack(tb);
    const Bits tb_parity = parity_bits(tb_crc_type(s->tb_bits), tb);
    Bits b = tb;
    test::append(b, tb_parity);
    ASSERT_EQ(b.size(), size_t{s->n_blocks} * s->out_bits);

    for (size_t r = 0; r < s->n_blocks; ++r) {
      Bits expected = test::slice(b, r * s->out_bits, s->out_bits);
      if (s->n_blocks > 1) {
        const Bits parity = parity_bits(CrcType::Crc24B, expected);
        test::append(expected, parity);
      }
      ASSERT_EQ(expected.size(), s->info_bits);
      LdpcInfoBits c{};
      c.words.fill(~uint64_t{0});
      {
        const rt::RtScope scope;
        code_block(*s, packed.data(), to_value(tb_parity), r, c);
      }
      const Bits got = test::to_bits(c.words);
      EXPECT_EQ(test::slice(got, 0, expected.size()), expected) << r;
      EXPECT_TRUE(test::all_zero(test::slice(got, expected.size(), got.size() - expected.size())));
    }
  }
}

}  // namespace
}  // namespace gstack::phy
