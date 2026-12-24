// encode() against the vectors of tests/reference, the generator matrices of Sionna and the parity
// check matrix of TS 38.212 V17.13.0 5.3.2 multiplied out bit by bit.

#include "phy/ldpc/encoder.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <random>
#include <vector>

#include "common/rt/guard.h"
#include "tests/common/rt_guard/require.h"
#include "tests/phy/ldpc_encoder/ldpc_test_util.h"
#include "tests/vectors/io/vector_file.h"

GSTACK_REQUIRE_RT_GUARD();

namespace gstack::phy {
namespace {

using test::Bits;
using vectors::VectorFile;

constexpr uint64_t kAllRows = ~uint64_t{0} >> 18;  // 46; base graph 2 has fewer

uint64_t all_rows(uint8_t base_graph) {
  return kAllRows >> (46 - test::kGraphSizes[base_graph - 1].rows);
}

Bits run_encoder(uint8_t base_graph, uint16_t z, const Bits& info, uint64_t rows) {
  LdpcInfoBits c{};
  test::to_words(info, c.words);
  // The result must not depend on what was there before.
  LdpcCodedBits d{};
  d.words.fill(~uint64_t{0});
  {
    const rt::RtScope scope;
    encode(base_graph, z, rows, c, d);
  }
  return test::to_bits(d.words);
}

// d, then zeros up to the end of the array.
void expect_coded_bits(const Bits& got, const Bits& expected) {
  ASSERT_LE(expected.size(), got.size());
  EXPECT_EQ(test::slice(got, 0, expected.size()), expected);
  EXPECT_TRUE(test::all_zero(test::slice(got, expected.size(), got.size() - expected.size())));
}

TEST(LdpcEncoder, ReferenceVectorsOfEveryLiftingSize) {
  const VectorFile file = VectorFile::open("coding/ldpc_encode.vec");
  ASSERT_EQ(file.cases().size(), 2 * 51 * 2);
  for (const auto& c : file.cases()) {
    SCOPED_TRACE(c.name());
    const auto base_graph = static_cast<uint8_t>(c["base_graph"].integer());
    const auto z = static_cast<uint16_t>(c["z"].integer());
    const Bits info = c["info"].unpack_bits();
    const Bits expected = c["d"].unpack_bits();
    ASSERT_EQ(expected.size(), (base_graph == 1 ? 66U : 50U) * z);
    expect_coded_bits(run_encoder(base_graph, z, info, all_rows(base_graph)), expected);
  }
}

// Every row on its own and random sets: the parity bits of the rows asked for, zeros in the others.
TEST(LdpcEncoder, ComputesOnlyTheRowsAskedFor) {
  const VectorFile file = VectorFile::open("coding/ldpc_encode.vec");
  std::mt19937_64 random(1);
  for (const auto& c : file.cases()) {
    SCOPED_TRACE(c.name());
    const auto base_graph = static_cast<uint8_t>(c["base_graph"].integer());
    const auto z = static_cast<uint16_t>(c["z"].integer());
    const test::GraphSize& size = test::kGraphSizes[base_graph - 1];
    const Bits info = c["info"].unpack_bits();
    const Bits whole = c["d"].unpack_bits();

    std::vector<uint64_t> sets = {0, random() & all_rows(base_graph),
                                  random() & random() & all_rows(base_graph)};
    if (z == 7 || z == 384 || z == 352) {
      for (size_t row = 0; row < size.rows; ++row) {
        sets.push_back(uint64_t{1} << row);
      }
    }
    for (const uint64_t rows : sets) {
      Bits expected = whole;
      for (size_t row = 4; row < size.rows; ++row) {
        if ((rows >> row & 1) == 0) {
          std::fill_n(expected.begin() + static_cast<ptrdiff_t>((size.info_columns - 2 + row) * z),
                      z, uint8_t{0});
        }
      }
      expect_coded_bits(run_encoder(base_graph, z, info, rows), expected);
    }
  }
}

// H * (c, w) = 0: with the entry V_ij in row i and column j, check k of the row contains bit
// (k + V_ij) mod Z_c of the column.
template <size_t kEdges>
bool all_checks_hold(const uint16_t (&table)[kEdges][10], size_t rows, size_t z, size_t set,
                     const Bits& word) {
  std::vector<uint8_t> checks(rows * z);
  for (const auto& entry : table) {
    for (size_t k = 0; k < z; ++k) {
      checks[entry[0] * z + k] ^= word[entry[1] * z + (k + entry[2 + set]) % z];
    }
  }
  return std::all_of(checks.begin(), checks.end(), [](uint8_t check) { return check == 0; });
}

TEST(LdpcEncoder, EveryCodeWordFulfilsTheParityChecks) {
  std::mt19937_64 random(2);
  size_t codes = 0;
  for (size_t set = 0; set < 8; ++set) {
    for (const uint16_t z : ts38212::kLiftingSets[set]) {
      if (z == 0) {
        continue;
      }
      for (const uint8_t base_graph : {uint8_t{1}, uint8_t{2}}) {
        const test::GraphSize& size = test::kGraphSizes[base_graph - 1];
        for (int repetition = 0; repetition < 4; ++repetition) {
          const size_t k = size_t{size.info_columns} * z;
          const Bits info = test::random_bits(random, k);
          const Bits d = run_encoder(base_graph, z, info, all_rows(base_graph));
          Bits word = test::slice(info, 0, size_t{2} * z);
          test::append(word, test::slice(d, 0, size_t{size.columns - 2} * z));
          ASSERT_EQ(test::slice(word, 0, k), info);
          ASSERT_TRUE(base_graph == 1
                          ? all_checks_hold(ts38212::kBaseGraph1, size.rows, z, set, word)
                          : all_checks_hold(ts38212::kBaseGraph2, size.rows, z, set, word))
              << "BG" << int{base_graph} << " Z " << z;
        }
        ++codes;
      }
    }
  }
  EXPECT_EQ(codes, 2 * 51);
}

TEST(LdpcEncoder, GeneratorMatricesOfSionna) {
  const VectorFile file = VectorFile::open("../phy/ldpc_encoder/sionna.vec");
  size_t codes = 0;
  for (const auto& c : file.cases()) {
    if (!c.name().starts_with("ldpc/")) {
      continue;
    }
    SCOPED_TRACE(c.name());
    const auto base_graph = static_cast<uint8_t>(c["base_graph"].integer());
    const auto z = static_cast<uint16_t>(c["z"].integer());
    const size_t words = c["info"].shape()[0];
    const size_t k = c["info"].shape()[1];
    const size_t n = c["coded"].shape()[1];
    const Bits info = c["info"].unpack_bits();
    const Bits coded = c["coded"].unpack_bits();
    for (size_t word = 0; word < words; ++word) {
      const Bits d =
          run_encoder(base_graph, z, test::slice(info, word * k, k), all_rows(base_graph));
      // Without the filler bits.
      const size_t filler_begin = k - size_t{2} * z;
      const size_t filler_end = size_t{test::kGraphSizes[base_graph - 1].info_columns - 2} * z;
      Bits sent = test::slice(d, 0, filler_begin);
      test::append(sent, test::slice(d, filler_end, n - filler_begin));
      EXPECT_EQ(sent, test::slice(coded, word * n, n));
    }
    ++codes;
  }
  EXPECT_EQ(codes, 28);
}

}  // namespace
}  // namespace gstack::phy
