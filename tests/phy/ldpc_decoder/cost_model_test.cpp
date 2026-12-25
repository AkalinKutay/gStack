// The cost model against the numbers printed in phy.md 5.3.

#include "phy/ldpc/cpu/cost_model.h"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <random>

#include "common/rt/guard.h"
#include "phy/ldpc/cpu/calibration.h"
#include "phy/ldpc/row_set.h"

namespace gstack::phy {
namespace {

constexpr uint8_t kZ384 = lifting_index(384);

uint32_t cycles_of(const LdpcCostModel& model, uint8_t base_graph, uint64_t rows,
                   uint8_t iterations) {
  const rt::RtScope scope;
  return model.cycles(base_graph, kZ384, rows, iterations);
}

LdpcCostModel model_of(uint8_t base_graph, const std::array<float, 3>& it4,
                       const std::array<float, 3>& it8) {
  LdpcCostModel model{};
  model.cost.at(base_graph - 1U)[kZ384] = fit_cost(base_graph, it4, it8);
  return model;
}

TEST(LdpcCostModel, MeasuresTheRowSetsOfTheDocument) {
  constexpr std::array<std::array<RowCount, 3>, 2> kExpected = {
      {{{{4, 76}, {18, 179}, {46, 316}}}, {{{4, 36}, {16, 99}, {42, 197}}}}};
  for (const uint8_t base_graph : {uint8_t{1}, uint8_t{2}}) {
    const std::array<uint64_t, kCostRowSets> sets = cost_row_sets(base_graph);
    for (size_t i = 0; i < sets.size(); ++i) {
      EXPECT_EQ(sets[i] & kCoreRows, kCoreRows);
      const RowCount count = count_rows(base_graph, sets[i]);
      const RowCount& expected = kExpected.at(base_graph - 1U).at(i);
      EXPECT_EQ(count.rows, expected.rows);
      EXPECT_EQ(count.edges, expected.edges);
    }
  }
}

TEST(LdpcCostModel, AgreesWithTheMeasuredRowSets) {
  const std::array<float, 3> it4 = {44e3F, 83e3F, 130e3F};
  const std::array<float, 3> it8 = {77e3F, 156e3F, 250e3F};
  const LdpcCostModel model = model_of(1, it4, it8);
  const std::array<uint64_t, kCostRowSets> sets = cost_row_sets(1);
  for (size_t i = 0; i < sets.size(); ++i) {
    EXPECT_NEAR(cycles_of(model, 1, sets[i], 4), it4.at(i), 2);
    EXPECT_NEAR(cycles_of(model, 1, sets[i], 8), it8.at(i), 2);
    EXPECT_NEAR(cycles_of(model, 1, sets[i], 6), (it4.at(i) + it8.at(i)) / 2, 2);
    EXPECT_NEAR(cycles_of(model, 1, sets[i], 5), (3 * it4.at(i) + it8.at(i)) / 4, 2);
  }
}

// The second and third HARQ buffer of phy.md 5.3, which no part of the fit has seen. P and E core,
// 4 and 8 iterations; the largest error printed there is 1.8 %, the values are rounded to 1000, and
// the first table is up to 13 % slower on the E core.
TEST(LdpcCostModel, PredictsOtherRowSets) {
  constexpr uint64_t kSecond = 0xF | ((uint64_t{2} << 35) - (uint64_t{1} << 13));
  constexpr uint64_t kThird = 0xF | ((uint64_t{2} << 45) - (uint64_t{1} << 13));
  const LdpcCostModel p = model_of(1, {44e3F, 83e3F, 130e3F}, {77e3F, 156e3F, 250e3F});
  EXPECT_NEAR(cycles_of(p, 1, kSecond, 4), 88e3, 0.03 * 88e3);
  EXPECT_NEAR(cycles_of(p, 1, kSecond, 8), 166e3, 0.03 * 166e3);
  EXPECT_NEAR(cycles_of(p, 1, kThird, 4), 103e3, 0.03 * 103e3);
  EXPECT_NEAR(cycles_of(p, 1, kThird, 8), 195e3, 0.03 * 195e3);
}

// 1 for the cycles of the document itself, and the worst corner counts.
TEST(LdpcCostModel, ComparesWithTheDocument) {
  EXPECT_NEAR(detail::slowest_corner(model_of(1, {44e3F, 83e3F, 130e3F}, {77e3F, 156e3F, 250e3F}),
                                     CoreClass::P),
              1, 0.001);
  EXPECT_NEAR(detail::slowest_corner(model_of(1, {71e3F, 136e3F, 225e3F}, {61e3F, 126e3F, 868e3F}),
                                     CoreClass::E),
              2, 0.001);
  EXPECT_EQ(detail::slowest_corner(LdpcCostModel{}, CoreClass::E), 0);
}

// Every point is that of the slowest worker of the class, and 8 iterations take at least 1.5 times
// as long as 4.
TEST(LdpcCostModel, TheSlowestWorkerCounts) {
  const std::array<detail::CostPoints, 3> workers = {{
      {{{40e3F, 90e3F, 120e3F}, {77e3F, 156e3F, 100e3F}}},
      {{{44e3F, 80e3F, 130e3F}, {70e3F, 100e3F, 170e3F}}},
      {{{42e3F, 83e3F, 125e3F}, {76e3F, 150e3F, 180e3F}}},
  }};
  const std::array<float, 3> it4 = {44e3F, 90e3F, 130e3F};
  const std::array<float, 3> it8 = {77e3F, 156e3F, 1.5F * 130e3F};
  const std::array<uint64_t, kCostRowSets> sets = cost_row_sets(1);
  LdpcCostModel model{};
  model.cost[0][kZ384] = detail::slowest_cost(1, workers);
  for (size_t i = 0; i < sets.size(); ++i) {
    EXPECT_NEAR(cycles_of(model, 1, sets[i], 4), it4.at(i), 2);
    EXPECT_NEAR(cycles_of(model, 1, sets[i], 8), it8.at(i), 2);
  }
  model.cost[0][kZ384] = detail::slowest_cost(1, {});  // a class without workers
  EXPECT_EQ(cycles_of(model, 1, sets[2], 8), 0);
}

// One cycle per edge: the model counts the edges like count_rows().
TEST(LdpcCostModel, CountsRowsAndEdges) {
  std::mt19937_64 random(1);
  for (const uint8_t base_graph : {uint8_t{1}, uint8_t{2}}) {
    const float core = base_graph == 1 ? 76 : 36;
    LdpcCostModel model{};
    const LdpcCostModel::Fit fit{.core = core + 1000 * 4, .per_row = 1000, .per_edge = 1};
    model.cost.at(base_graph - 1U)[kZ384] = {.it4 = fit, .it8 = fit};
    const uint64_t all = (uint64_t{1} << kBaseGraphs[base_graph - 1].rows) - 1;
    for (int i = 0; i < 2000; ++i) {
      const uint64_t rows = kCoreRows | (random() & all);
      const RowCount count = count_rows(base_graph, rows);
      ASSERT_EQ(cycles_of(model, base_graph, rows, 8), 1000U * count.rows + count.edges);
    }
  }
}

}  // namespace
}  // namespace gstack::phy
