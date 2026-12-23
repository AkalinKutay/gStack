#pragma once

#include <bit>
#include <cstdint>

#include "common/types.h"
#include "phy/ldpc/tables/ts38212_ldpc.h"

// The tables of TS 38.212 V17.13.0 5.3.2 as encoder and decoder walk through them: row by row, with
// the shifts already reduced to the lifting size, so that one code block touches a few consecutive
// cache lines. No pointers: CudaL1 copies the tables to the GPU as they are.
namespace gstack::phy {

inline constexpr uint32_t kMaxGraphRows = 46;
inline constexpr uint32_t kMaxGraphColumns = 68;
inline constexpr uint32_t kMaxGraphEdges = 316;
inline constexpr uint32_t kMaxLiftingSize = 384;
inline constexpr uint32_t kLiftingSizeCount = 51;

namespace detail {
// Number of lifting sizes in the sets before i_LS.
inline constexpr uint8_t kLiftingSetBegin[8] = {0, 8, 16, 23, 29, 35, 41, 46};
}  // namespace detail

// Set index i_LS of a lifting size of Table 5.3.2-1: set i holds 2i + 1 times powers of two.
[[nodiscard]] constexpr uint8_t lifting_set(uint16_t lifting_size) noexcept {
  return static_cast<uint8_t>(lifting_size >> std::countr_zero(lifting_size) >> 1);
}

// Position of a lifting size in kLiftingSizes and in BaseGraph::shift.
[[nodiscard]] constexpr uint8_t lifting_index(uint16_t lifting_size) noexcept {
  const uint8_t set = lifting_set(lifting_size);
  // Set 0 starts at 2, the others at their odd number.
  const int doublings = std::countr_zero(lifting_size) - (set == 0 ? 1 : 0);
  return static_cast<uint8_t>(detail::kLiftingSetBegin[set] + doublings);
}

struct LiftingSizeList {
  uint16_t z[kLiftingSizeCount];
};

// Table 5.3.2-1, set by set and ascending within a set.
inline constexpr LiftingSizeList kLiftingSizes = [] {
  LiftingSizeList list{};
  for (const auto& set : ts38212::kLiftingSets) {
    for (const uint16_t z : set) {
      if (z != 0) {
        list.z[lifting_index(z)] = z;
      }
    }
  }
  return list;
}();

struct alignas(kCacheLine) BaseGraph {
  uint16_t rows;          // BG1 46, BG2 42
  uint16_t columns;       // BG1 68, BG2 52
  uint16_t info_columns;  // BG1 22, BG2 10; the first 2 are never transmitted
  uint16_t edges;         // BG1 316, BG2 197
  // Entries row_begin[r] to row_begin[r + 1] - 1 belong to row r, in ascending column order.
  uint16_t row_begin[kMaxGraphRows + 1];
  alignas(kCacheLine) uint8_t column[kMaxGraphEdges];
  // shift[lifting_index(Z_c)][entry] = V_ij mod Z_c: check k of the row contains bit
  // (k + shift) mod Z_c of the column. Every list starts on a cache line.
  alignas(kCacheLine) uint16_t shift[kLiftingSizeCount][320];
};

namespace detail {

template <uint32_t kEdges>
constexpr BaseGraph make_base_graph(const uint16_t (&table)[kEdges][10], uint16_t columns,
                                    uint16_t info_columns) noexcept {
  BaseGraph graph{};
  graph.rows = static_cast<uint16_t>(table[kEdges - 1][0] + 1);
  graph.columns = columns;
  graph.info_columns = info_columns;
  graph.edges = kEdges;
  for (uint32_t e = 0; e < kEdges; ++e) {
    graph.column[e] = static_cast<uint8_t>(table[e][1]);
    for (uint32_t row = table[e][0] + 1U; row <= kMaxGraphRows; ++row) {
      ++graph.row_begin[row];
    }
  }
  for (uint32_t i = 0; i < kLiftingSizeCount; ++i) {
    const uint16_t z = kLiftingSizes.z[i];
    const uint32_t set = lifting_set(z);
    for (uint32_t e = 0; e < kEdges; ++e) {
      graph.shift[i][e] = static_cast<uint16_t>(table[e][2 + set] % z);
    }
  }
  return graph;
}

}  // namespace detail

// kBaseGraphs[base_graph - 1]
inline constexpr BaseGraph kBaseGraphs[2] = {
    detail::make_base_graph(ts38212::kBaseGraph1, 68, 22),
    detail::make_base_graph(ts38212::kBaseGraph2, 52, 10),
};

}  // namespace gstack::phy
