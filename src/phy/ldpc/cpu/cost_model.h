#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "common/rt/rt_path.h"
#include "phy/ldpc/tables/base_graph.h"

namespace gstack::phy {

// Cycles of one code block on one kind of core (phy.md 5.4). For a given lifting size the time is
// linear in the number of active rows and in the number of their edges.
struct LdpcCostModel {
  struct Fit {  // core: with rows 0 to 3 only; the others for what the set has beyond them
    float core, per_row, per_edge;
  };
  struct Cost {  // 4 and 8 iterations; linear in between
    Fit it4, it8;
  };

  // z_index: lifting_index() of the lifting size. active_rows includes rows 0 to 3.
  [[nodiscard]] GSTACK_RT uint32_t cycles(uint8_t base_graph, uint8_t z_index, uint64_t active_rows,
                                          uint8_t iterations) const noexcept;

  std::array<std::array<Cost, kLiftingSizeCount>, 2> cost;  // [base_graph - 1][z_index]
};

inline constexpr size_t kCostRowSets = 3;

// The row sets to measure: rows 0 to 3; these and the third of the others with most edges; all.
[[nodiscard]] std::array<uint64_t, kCostRowSets> cost_row_sets(uint8_t base_graph) noexcept;

// The model that agrees with the measured cycles of the row sets above after 4 and 8 iterations.
[[nodiscard]] LdpcCostModel::Cost fit_cost(
    uint8_t base_graph, const std::array<float, kCostRowSets>& cycles_it4,
    const std::array<float, kCostRowSets>& cycles_it8) noexcept;

}  // namespace gstack::phy
