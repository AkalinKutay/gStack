#pragma once

#include <bit>
#include <cstdint>

#include "common/rt/rt_path.h"
#include "phy/ldpc/tables/base_graph.h"

// The rows of the base graph that take part in decoding (phy.md 4.1), as a mask: bit r is row r.
// CpuL1 and CudaL1 both use these functions.
namespace gstack::phy {

inline constexpr uint64_t kCoreRows = 0xF;

// Rows of one transmission: the core rows and every other row whose parity column, which no other
// row has, got at least one bit. first and span: the positions of the circular buffer that rate
// matching ran through, filler bits included, from k0 < n_cb on and back to 0 at n_cb. A span of
// n_cb or more covers the whole buffer. Retransmissions: OR of the results.
[[nodiscard]] GSTACK_RT constexpr uint64_t received_rows(uint8_t base_graph, uint16_t lifting_size,
                                                         uint32_t n_cb, uint32_t first,
                                                         uint32_t span) noexcept {
  // The buffer starts behind the 2 columns that are never sent (TS 38.212 V17.13.0 5.3.2).
  const uint32_t row0_column = kBaseGraphs[base_graph - 1].info_columns - 2U;
  // Rows whose parity column has a position in [begin, end).
  const auto rows_in = [=](uint32_t begin, uint32_t end) noexcept -> uint64_t {
    const uint32_t begin_column = begin / lifting_size;
    const uint32_t end_column = (end + lifting_size - 1U) / lifting_size;
    const uint32_t begin_row = begin_column > row0_column ? begin_column - row0_column : 0;
    const uint32_t end_row = end_column > row0_column ? end_column - row0_column : 0;
    return ((uint64_t{1} << end_row) - 1) & ~((uint64_t{1} << begin_row) - 1);
  };
  if (span == 0) {
    return kCoreRows;
  }
  if (span >= n_cb) {
    return kCoreRows | rows_in(0, n_cb);
  }
  const uint32_t end = first + span;
  if (end <= n_cb) {
    return kCoreRows | rows_in(first, end);
  }
  return kCoreRows | rows_in(first, n_cb) | rows_in(0, end - n_cb);
}

struct RowCount {
  uint8_t rows;
  uint16_t edges;
};

[[nodiscard]] GSTACK_RT constexpr RowCount count_rows(uint8_t base_graph,
                                                      uint64_t active_rows) noexcept {
  const BaseGraph& graph = kBaseGraphs[base_graph - 1];
  uint32_t edges = 0;
  for (uint64_t rest = active_rows; rest != 0; rest &= rest - 1) {
    const int row = std::countr_zero(rest);
    edges += static_cast<uint32_t>(graph.row_begin[row + 1] - graph.row_begin[row]);
  }
  return {static_cast<uint8_t>(std::popcount(active_rows)), static_cast<uint16_t>(edges)};
}

}  // namespace gstack::phy
