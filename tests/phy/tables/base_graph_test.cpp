// The LDPC tables: structure, and every parity check on the code words of the reference encoder,
// which read the tables of the standard with a parser of its own.

#include "phy/ldpc/tables/base_graph.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <set>
#include <type_traits>
#include <utility>
#include <vector>

#include "tests/vectors/io/vector_file.h"

namespace gstack::phy {
namespace {

using vectors::VectorFile;

// CudaL1 copies them byte by byte.
static_assert(std::is_trivially_copyable_v<BaseGraph>);
static_assert(std::is_trivially_copyable_v<LiftingSizeList>);

uint32_t shift_of(const BaseGraph& graph, uint32_t entry, uint16_t lifting_size) {
  return graph.shift[lifting_index(lifting_size)][entry];
}

TEST(LiftingSizes, IndexIsAOneToOneMapOfTheTable) {
  std::set<uint8_t> indices;
  for (uint8_t set = 0; set < 8; ++set) {
    for (const uint16_t z : ts38212::kLiftingSets[set]) {
      if (z != 0) {
        EXPECT_EQ(lifting_set(z), set) << z;
        ASSERT_LT(lifting_index(z), kLiftingSizeCount) << z;
        EXPECT_EQ(kLiftingSizes.z[lifting_index(z)], z);
        indices.insert(lifting_index(z));
      }
    }
  }
  EXPECT_EQ(indices.size(), kLiftingSizeCount);
}

// TS 38.212 V17.13.0 5.3.2; numbers of entries: phy.md 4.1.
TEST(BaseGraph, Structure) {
  struct Shape {
    uint32_t rows, columns, info_columns, edges, core_edges;
  };
  constexpr Shape kShapes[2] = {{46, 68, 22, 316, 76}, {42, 52, 10, 197, 36}};
  for (size_t i = 0; i < 2; ++i) {
    const BaseGraph& graph = kBaseGraphs[i];
    const Shape& shape = kShapes[i];
    EXPECT_EQ(graph.rows, shape.rows);
    EXPECT_EQ(graph.columns, shape.columns);
    EXPECT_EQ(graph.info_columns, shape.info_columns);
    EXPECT_EQ(graph.edges, shape.edges);
    EXPECT_EQ(graph.row_begin[0], 0);
    EXPECT_EQ(graph.row_begin[4], shape.core_edges);
    for (uint32_t row = graph.rows; row <= kMaxGraphRows; ++row) {
      EXPECT_EQ(graph.row_begin[row], shape.edges) << "row " << row;
    }
    std::vector<uint32_t> weight(graph.columns);
    for (uint32_t row = 0; row < graph.rows; ++row) {
      ASSERT_LT(graph.row_begin[row], graph.row_begin[row + 1]) << "row " << row;
      for (uint32_t e = graph.row_begin[row]; e < graph.row_begin[row + 1]; ++e) {
        ASSERT_LT(graph.column[e], graph.columns) << "entry " << e;
        if (e > graph.row_begin[row]) {
          EXPECT_LT(graph.column[e - 1], graph.column[e]) << "entry " << e;
        }
        ++weight[graph.column[e]];
      }
    }
    EXPECT_EQ(std::count(weight.begin(), weight.end(), 0U), 0);
    for (const uint16_t z : kLiftingSizes.z) {
      for (uint32_t e = 0; e < graph.edges; ++e) {
        ASSERT_LT(shift_of(graph, e, z), z);
      }
    }

    // Rows 4 and up end in a parity column of their own, an identity matrix.
    for (uint32_t row = 4; row < graph.rows; ++row) {
      const uint32_t last = graph.row_begin[row + 1] - 1U;
      EXPECT_EQ(graph.column[last], graph.info_columns + row);
      EXPECT_EQ(weight[graph.column[last]], 1) << "row " << row;
      for (const uint16_t z : kLiftingSizes.z) {
        EXPECT_EQ(shift_of(graph, last, z), 0) << "row " << row << " Z " << z;
      }
    }
  }
}

// What the encoder relies on (phy.md 4.1): the sum of the core rows leaves the first parity column
// with one shift, and the other three columns cancel out.
TEST(BaseGraph, SumOfTheCoreRowsGivesTheFirstParityColumn) {
  for (size_t i = 0; i < 2; ++i) {
    const BaseGraph& graph = kBaseGraphs[i];
    for (const uint16_t z : kLiftingSizes.z) {
      std::set<std::pair<uint32_t, uint32_t>> odd;  // column, shift
      for (uint32_t e = 0; e < graph.row_begin[4]; ++e) {
        const std::pair<uint32_t, uint32_t> entry(graph.column[e], shift_of(graph, e, z));
        if (entry.first >= graph.info_columns && !odd.insert(entry).second) {
          odd.erase(entry);
        }
      }
      const uint8_t set = lifting_set(z);
      uint32_t expected = 0;
      if (i == 0 && set == 6) {
        expected = 105U % z;
      } else if (i == 1 && set != 3 && set != 7) {
        expected = 1;
      }
      ASSERT_EQ(odd.size(), 1) << "BG" << i + 1 << " Z " << z;
      EXPECT_EQ(*odd.begin(), std::make_pair(uint32_t{graph.info_columns}, expected))
          << "BG" << i + 1 << " Z " << z;
    }
  }
}

TEST(BaseGraph, ReferenceCodeWordsFulfilEveryCheck) {
  const VectorFile file = VectorFile::open("coding/ldpc_encode.vec");
  std::set<std::pair<int64_t, int64_t>> codes;
  for (const auto& c : file.cases()) {
    const BaseGraph& graph = kBaseGraphs[c["base_graph"].integer() - 1];
    const auto z = static_cast<uint16_t>(c["z"].integer());
    ASSERT_EQ(lifting_set(z), c["i_ls"].integer());
    ASSERT_EQ(kLiftingSizes.z[lifting_index(z)], z);
    codes.emplace(c["base_graph"].integer(), z);

    // d starts behind the first two columns, which only the information bits still hold.
    std::vector<uint8_t> word = c["info"].unpack_bits();
    const std::vector<uint8_t> d = c["d"].unpack_bits();
    word.resize(size_t{2} * z);
    word.insert(word.end(), d.begin(), d.end());
    ASSERT_EQ(word.size(), size_t{graph.columns} * z);

    for (uint32_t row = 0; row < graph.rows; ++row) {
      for (uint32_t k = 0; k < z; ++k) {
        uint32_t sum = 0;
        for (uint32_t e = graph.row_begin[row]; e < graph.row_begin[row + 1]; ++e) {
          sum ^= word[graph.column[e] * uint32_t{z} + (k + shift_of(graph, e, z)) % z];
        }
        ASSERT_EQ(sum, 0) << c.name() << " row " << row << " check " << k;
      }
    }
  }
  EXPECT_EQ(codes.size(), 2 * kLiftingSizeCount);
}

}  // namespace
}  // namespace gstack::phy
