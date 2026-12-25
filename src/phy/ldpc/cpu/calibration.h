#pragma once

#include <array>
#include <cstdint>
#include <span>

#include "common/exec/worker_pool.h"
#include "phy/ldpc/cpu/cost_model.h"
#include "phy/ldpc/cpu/cpu_decoder.h"

namespace gstack::phy::detail {

// Measures the cost model of both core classes with all workers at once, so that what they share
// counts as well (phy.md 5.4). The pool must have nothing else to do.
[[nodiscard]] LdpcCosts measure_costs(WorkerPool& pool, std::span<const WorkerSpec> workers);

// Cycles of the row sets of cost_row_sets() after 4 and after 8 iterations.
using CostPoints = std::array<std::array<float, kCostRowSets>, 2>;

// The model of one code from what the workers of a class have measured: the slowest one counts, in
// every point.
[[nodiscard]] LdpcCostModel::Cost slowest_cost(uint8_t base_graph,
                                               std::span<const CostPoints> workers) noexcept;

// Cycles of a core class relative to those that phy.md 5.3 found on the reference machine: the
// largest ratio of the six values for base graph 1 and Z_c = 384. 0 for a class without workers.
[[nodiscard]] double slowest_corner(const LdpcCostModel& model, CoreClass core) noexcept;

}  // namespace gstack::phy::detail
