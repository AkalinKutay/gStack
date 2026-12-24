#pragma once

#include <cstddef>
#include <cstdint>

#include "ran/api/config.h"
#include "ran/api/ue_config.h"

namespace gstack::ran::test {

// The members that the DCI module reads (ran-protocols.md 2.2, 2.4, 6.1).
inline CellConfig cell_config(uint16_t carrier_n_rb, uint8_t coreset0_n_rb = 48) {
  CellConfig cell{};
  cell.phy.carrier_n_rb = carrier_n_rb;
  cell.coreset0_n_rb = coreset0_n_rb;
  return cell;
}

inline UeL2Config ue_config(size_t n_pdsch = 2, size_t n_pusch = 8, size_t n_k1 = 8,
                            uint8_t pdsch_dmrs_type = 1, uint8_t pusch_dmrs_type = 1) {
  UeL2Config ue{};
  ue.pdsch.dmrs_type = pdsch_dmrs_type;
  ue.pusch.dmrs_type = pusch_dmrs_type;
  ue.pdsch.alloc.resize(n_pdsch);
  ue.pusch.alloc.resize(n_pusch);
  ue.pucch.dl_data_to_ul_ack.resize(n_k1);
  return ue;
}

}  // namespace gstack::ran::test
