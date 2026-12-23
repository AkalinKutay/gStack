// The Polar tables against those of tests/reference, which were read from the standard with a
// parser of its own.

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <span>
#include <vector>

#include "phy/polar/tables/ts38212_polar.h"
#include "tests/vectors/io/vector_file.h"

namespace gstack::phy {
namespace {

template <class T>
void expect_permutation_equal_to(std::span<const T> table, std::span<const T> reference) {
  EXPECT_TRUE(std::equal(table.begin(), table.end(), reference.begin(), reference.end()));
  std::vector<bool> seen(table.size());
  for (const T value : table) {
    ASSERT_LT(value, table.size());
    EXPECT_FALSE(seen[value]) << value;
    seen[value] = true;
  }
}

TEST(PolarTables, EqualTheReferenceAndArePermutations) {
  const auto file = vectors::VectorFile::open("coding/polar.vec");
  const auto& tables = file["tables"];
  expect_permutation_equal_to<uint16_t>(ts38212::kPolarSequence,
                                        tables["sequence"].array<uint16_t>());
  expect_permutation_equal_to<uint8_t>(ts38212::kPolarInputInterleaver,
                                       tables["input_interleaver"].array<uint8_t>());
  expect_permutation_equal_to<uint8_t>(ts38212::kPolarSubBlockInterleaver,
                                       tables["sub_block"].array<uint8_t>());
}

}  // namespace
}  // namespace gstack::phy
