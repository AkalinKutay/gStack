#include "phy/ldpc/cpu/cost_model.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>

#include "phy/ldpc/row_set.h"

namespace gstack::phy {
namespace {

constexpr uint32_t kCoreRowCount = 4;

// kDegreeBits[base_graph - 1][k]: the rows whose number of edges has bit k set. A plan asks for the
// cost of up to 16 TBs up to 34 times, too often for a loop over the rows.
constexpr size_t kDegreeBitCount = 5;
constexpr auto kDegreeBits = [] {
  std::array<std::array<uint64_t, kDegreeBitCount>, 2> bits{};
  for (size_t g = 0; g < 2; ++g) {
    for (uint32_t row = 0; row < kBaseGraphs[g].rows; ++row) {
      const uint32_t degree = count_rows(static_cast<uint8_t>(g + 1), uint64_t{1} << row).edges;
      for (size_t k = 0; k < kDegreeBitCount; ++k) {
        bits[g][k] |= uint64_t{degree >> k & 1} << row;
      }
    }
  }
  return bits;
}();

constexpr RowCount count_quickly(uint8_t base_graph, uint64_t rows) noexcept {
  const std::array<uint64_t, kDegreeBitCount>& bits = kDegreeBits[base_graph - 1];
  int edges = 0;
  for (size_t k = 0; k < kDegreeBitCount; ++k) {
    edges += std::popcount(rows & bits[k]) << k;
  }
  return {static_cast<uint8_t>(std::popcount(rows)), static_cast<uint16_t>(edges)};
}

// Rows and edges beyond the core rows.
struct Extra {
  float rows, edges;
};

constexpr std::array<uint16_t, 2> kCoreEdges = {count_quickly(1, kCoreRows).edges,
                                                count_quickly(2, kCoreRows).edges};

constexpr Extra extra(uint8_t base_graph, uint64_t rows) noexcept {
  const RowCount count = count_quickly(base_graph, rows);
  return {static_cast<float>(count.rows - kCoreRowCount),
          static_cast<float>(count.edges - kCoreEdges[base_graph - 1])};
}

}  // namespace

uint32_t LdpcCostModel::cycles(uint8_t base_graph, uint8_t z_index, uint64_t active_rows,
                               uint8_t iterations) const noexcept {
  const Cost& of = cost[base_graph - 1][z_index];
  const Extra more = extra(base_graph, active_rows);
  const auto at = [&](const Fit& fit) noexcept {
    return fit.core + fit.per_row * more.rows + fit.per_edge * more.edges;
  };
  const float four = at(of.it4);
  const float eight = at(of.it8);
  const float total = four + (static_cast<float>(iterations) - 4) / 4 * (eight - four);
  return static_cast<uint32_t>(std::max(total, 0.0F));
}

std::array<uint64_t, kCostRowSets> cost_row_sets(uint8_t base_graph) noexcept {
  const BaseGraph& graph = kBaseGraphs[base_graph - 1];
  const auto degree = [&](uint8_t row) noexcept {
    return graph.row_begin[row + 1] - graph.row_begin[row];
  };
  std::array<uint8_t, kMaxGraphRows> by_degree{};
  const size_t count = graph.rows - kCoreRowCount;
  for (size_t i = 0; i < count; ++i) {
    by_degree[i] = static_cast<uint8_t>(kCoreRowCount + i);
  }
  // Among equals the first row, so that the set does not depend on the library.
  std::sort(by_degree.begin(), by_degree.begin() + count, [&](uint8_t a, uint8_t b) noexcept {
    return degree(a) != degree(b) ? degree(a) > degree(b) : a < b;
  });
  uint64_t heavy = kCoreRows;
  for (size_t i = 0; i < count / 3; ++i) {
    heavy |= uint64_t{1} << by_degree[i];
  }
  return {kCoreRows, heavy, (uint64_t{1} << graph.rows) - 1};
}

LdpcCostModel::Cost fit_cost(uint8_t base_graph, const std::array<float, kCostRowSets>& cycles_it4,
                             const std::array<float, kCostRowSets>& cycles_it8) noexcept {
  const std::array<uint64_t, kCostRowSets> sets = cost_row_sets(base_graph);
  const Extra heavy = extra(base_graph, sets[1]);
  const Extra all = extra(base_graph, sets[2]);
  // Not 0: the heavy rows have more edges per row than all rows together.
  const float determinant = heavy.rows * all.edges - all.rows * heavy.edges;
  const auto fit = [&](const std::array<float, kCostRowSets>& cycles) noexcept {
    const float for_heavy = cycles[1] - cycles[0];
    const float for_all = cycles[2] - cycles[0];
    return LdpcCostModel::Fit{
        .core = cycles[0],
        .per_row = (for_heavy * all.edges - for_all * heavy.edges) / determinant,
        .per_edge = (heavy.rows * for_all - all.rows * for_heavy) / determinant};
  };
  return {.it4 = fit(cycles_it4), .it8 = fit(cycles_it8)};
}

}  // namespace gstack::phy
