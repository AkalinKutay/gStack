#pragma once

#include <cstdint>

#include "ran/api/config.h"
#include "ran/api/ue_config.h"

// The cell and the UEs of ran-protocols.md 2 and 6.1, written down from the tables there and not
// with the code of src/ran/rrc.
namespace gstack::ran::test {

struct CellChoice {
  uint16_t n_rb = 106;     // 51 | 106
  bool ssb_on_rb = false;  // k_SSB = 0; the SSB then touches 20 RBs instead of 21
  uint16_t phys_cell_id = 1;
};

CellConfig make_test_cell(const CellChoice& choice);

// u: PUCCH index, 0-35. Every second UE gets other lists of time allocations than SIB1 has:
// the same entries in another order, and for some only a part of them.
UeL2Config make_test_ue(const CellConfig& cell, uint8_t u);

}  // namespace gstack::ran::test
