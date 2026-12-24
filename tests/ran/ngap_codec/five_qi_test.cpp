#include "ran/ngap/codec/five_qi.h"

#include <gtest/gtest.h>

#include <map>

namespace gstack::ran::ngap {
namespace {

struct Characteristics {
  int priority, pdb_ms, per_exponent;
  bool gbr;
  int cn_pdb_ms;
};

// TS 23.501 V17.15.0 Table 5.7.4-1, by resource type, with the CN PDB of its notes: NOTE 13 20 ms,
// NOTE 7 10 ms, NOTE 6 5 ms, NOTE 5 2 ms, NOTE 4 1 ms. 5QI 74 has none of them.
const std::map<int, Characteristics> kTable = {
    // GBR
    {1, {20, 100, 2, true, 20}},
    {2, {40, 150, 3, true, 20}},
    {3, {30, 50, 3, true, 20}},
    {4, {50, 300, 6, true, 20}},
    {65, {7, 75, 2, true, 10}},
    {66, {20, 100, 2, true, 20}},
    {67, {15, 100, 3, true, 20}},
    {71, {56, 150, 6, true, 20}},
    {72, {56, 300, 4, true, 20}},
    {73, {56, 300, 8, true, 20}},
    {74, {56, 500, 8, true, 20}},
    {76, {56, 500, 4, true, 20}},
    // Non-GBR
    {5, {10, 100, 6, false, 20}},
    {6, {60, 300, 6, false, 20}},
    {7, {70, 100, 3, false, 20}},
    {8, {80, 300, 6, false, 20}},
    {9, {90, 300, 6, false, 20}},
    {10, {90, 1100, 6, false, 20}},
    {69, {5, 60, 6, false, 10}},
    {70, {55, 200, 6, false, 10}},
    {79, {65, 50, 2, false, 20}},
    {80, {68, 10, 6, false, 2}},
    // Delay-critical GBR
    {82, {19, 10, 4, true, 1}},
    {83, {22, 10, 4, true, 1}},
    {84, {24, 30, 5, true, 5}},
    {85, {21, 5, 5, true, 2}},
    {86, {18, 5, 4, true, 2}},
    {87, {25, 5, 3, true, 1}},
    {88, {25, 10, 3, true, 1}},
    {89, {25, 15, 4, true, 1}},
    {90, {25, 20, 4, true, 1}},
};

TEST(FiveQi, StandardizedCharacteristics) {
  for (int five_qi = 0; five_qi < 256; ++five_qi) {
    SCOPED_TRACE(five_qi);
    const auto qos = standardized_qos(static_cast<uint8_t>(five_qi));
    const auto row = kTable.find(five_qi);
    ASSERT_EQ(qos.has_value(), row != kTable.end());
    if (!qos) continue;
    const Characteristics& expected = row->second;
    EXPECT_EQ(qos->five_qi, five_qi);
    EXPECT_EQ(qos->priority_level, expected.priority);
    EXPECT_EQ(qos->an_pdb_ms, expected.pdb_ms - expected.cn_pdb_ms);
    EXPECT_EQ(qos->per_scalar, 1);
    EXPECT_EQ(qos->per_exponent, expected.per_exponent);
    EXPECT_EQ(qos->gbr, expected.gbr);
    EXPECT_EQ(qos->averaging_ms, expected.gbr ? 2000 : 0);
    EXPECT_FALSE(qos->notification_control);
    EXPECT_EQ(qos->gfbr_dl + qos->gfbr_ul + qos->mfbr_dl + qos->mfbr_ul, 0U);
  }
}

}  // namespace
}  // namespace gstack::ran::ngap
