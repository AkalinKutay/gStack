#include "ran/ngap/codec/five_qi.h"

#include <algorithm>
#include <array>

namespace gstack::ran::ngap {
namespace {

struct Row {
  uint8_t five_qi;
  bool gbr;  // also the delay-critical ones
  uint8_t priority_level;
  uint16_t pdb_ms, cn_pdb_ms;
  uint8_t per_exponent;  // the scalar is 1
};

// TS 23.501 V17.15.0 Table 5.7.4-1; CN PDB: its NOTES 4-7 and 13. 5QI 74 has no such note and gets
// the value of 5QI 76, which has the same PDB.
constexpr std::array kRows = {
    Row{1, true, 20, 100, 20, 2},  Row{2, true, 40, 150, 20, 3},   Row{3, true, 30, 50, 20, 3},
    Row{4, true, 50, 300, 20, 6},  Row{65, true, 7, 75, 10, 2},    Row{66, true, 20, 100, 20, 2},
    Row{67, true, 15, 100, 20, 3}, Row{71, true, 56, 150, 20, 6},  Row{72, true, 56, 300, 20, 4},
    Row{73, true, 56, 300, 20, 8}, Row{74, true, 56, 500, 20, 8},  Row{76, true, 56, 500, 20, 4},
    Row{5, false, 10, 100, 20, 6}, Row{6, false, 60, 300, 20, 6},  Row{7, false, 70, 100, 20, 3},
    Row{8, false, 80, 300, 20, 6}, Row{9, false, 90, 300, 20, 6},  Row{10, false, 90, 1100, 20, 6},
    Row{69, false, 5, 60, 10, 6},  Row{70, false, 55, 200, 10, 6}, Row{79, false, 65, 50, 20, 2},
    Row{80, false, 68, 10, 2, 6},  Row{82, true, 19, 10, 1, 4},    Row{83, true, 22, 10, 1, 4},
    Row{84, true, 24, 30, 5, 5},   Row{85, true, 21, 5, 2, 5},     Row{86, true, 18, 5, 2, 4},
    Row{87, true, 25, 5, 1, 3},    Row{88, true, 25, 10, 1, 3},    Row{89, true, 25, 15, 1, 4},
    Row{90, true, 25, 20, 1, 4},
};

}  // namespace

std::optional<FlowQos> standardized_qos(uint8_t five_qi) noexcept {
  const auto row = std::find_if(kRows.begin(), kRows.end(),
                                [&](const Row& other) { return other.five_qi == five_qi; });
  if (row == kRows.end()) return std::nullopt;
  FlowQos qos{};
  qos.five_qi = five_qi;
  qos.priority_level = row->priority_level;
  qos.gbr = row->gbr;
  qos.an_pdb_ms = static_cast<uint16_t>(row->pdb_ms - row->cn_pdb_ms);
  qos.averaging_ms = row->gbr ? kDefaultAveragingWindowMs : 0;
  qos.per_scalar = 1;
  qos.per_exponent = row->per_exponent;
  return qos;
}

}  // namespace gstack::ran::ngap
