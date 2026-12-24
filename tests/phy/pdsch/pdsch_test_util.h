#pragma once

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <span>
#include <stdexcept>
#include <vector>

#include "common/rt/guard.h"
#include "phy/downlink/pdsch.h"
#include "tests/phy/pdsch/grid_test_util.h"

namespace gstack::phy::test {

inline constexpr uint16_t kCRnti = 0x4601;
inline constexpr uint16_t kSiRnti = 0xFFFF;
inline constexpr uint16_t kPRnti = 0xFFFE;

inline SlotPoint slot_of(uint32_t slot) {
  return {.hsfn = 0, .sfn = 0, .slot = static_cast<uint8_t>(slot)};
}

inline uint16_t symbols(std::initializer_list<uint32_t> list) {
  uint32_t mask = 0;
  for (const uint32_t l : list) {
    mask |= uint32_t{1} << l;
  }
  return static_cast<uint16_t>(mask);
}

struct CellOptions {
  uint16_t offset_to_carrier = 0;
  uint16_t n_rb = 51;
  uint16_t ssb_crb = 16;  // c of phy.md 1.3
  uint8_t k_ssb = 0;
  uint8_t dmrs_type_a_position = 2;
};

// The frequencies follow from the relations of phy.md 1.3.
inline ConfigRequest make_cell(const CellOptions& options) {
  constexpr uint32_t kPointA = 632016;
  ConfigRequest cell{};
  cell.phys_cell_id = 41;
  cell.dl_point_a_arfcn = kPointA;
  cell.dl_carrier_center_arfcn =
      kPointA + 2 * (12U * options.offset_to_carrier + 6U * options.n_rb);
  cell.ssb_arfcn = kPointA + 24U * options.ssb_crb + options.k_ssb + 240;
  cell.offset_to_carrier = options.offset_to_carrier;
  cell.carrier_n_rb = options.n_rb;
  cell.dmrs_type_a_position = options.dmrs_type_a_position;
  return cell;
}

// A valid PDSCH of a UE in the 20 MHz cell: 20 PRBs, 13 symbols, 256QAM, MCS 20 of table 2.
// N'_RE = 156 - 24 = 132, N_info = 2640 * 8 * 682.5 / 1024 = 14076.6; TS 38.214 5.1.3.2: n = 8,
// N'_info = 14080, C = 2, TBS = 16 * 882 - 24 = 14088.
inline PdschPdu make_pdu() {
  PdschPdu pdu{};
  pdu.rnti = kCRnti;
  pdu.new_data = true;
  pdu.bwp_size = 51;
  pdu.mcs_index = 20;
  pdu.mcs_table = kMcsTable256Qam;
  pdu.qam_order = 8;
  pdu.code_rate_x10240 = 6825;
  pdu.tb_size_bytes = 14088 / 8;
  pdu.ldpc_base_graph = 1;
  pdu.tbs_lbrm_bytes = 75792 / 8;
  pdu.data_scrambling_id = 500;
  pdu.n_layers = 1;
  pdu.dmrs_symbol_mask = symbols({2, 11});
  pdu.dmrs_type = kDmrsType1;
  pdu.dmrs_scrambling_id = 500;
  pdu.n_cdm_groups_no_data = 2;
  pdu.dmrs_ports = 1;
  pdu.freq.type = kFreqAllocRange;
  pdu.freq.start_vrb = 10;
  pdu.freq.n_vrb = 20;
  pdu.vrb_bundle_size = 2;
  pdu.start_symbol = 1;
  pdu.n_symbols = 13;
  pdu.rate_match_ssb = true;
  return pdu;
}

// Bytes of a TB; exactly as many as the PDU has, so that the sanitizer sees a longer access.
inline std::vector<uint8_t> make_tb(size_t size, uint32_t seed = 1) {
  std::vector<uint8_t> tb(size);
  uint32_t x = seed * 2654435761U + 1;
  for (uint8_t& byte : tb) {
    x = x * 1103515245U + 12345U;
    byte = static_cast<uint8_t>(x >> 16);
  }
  return tb;
}

inline bool encode(const ConfigRequest& cell, SlotPoint slot, const PdschPdu& pdu,
                   std::span<const uint8_t> tb, uint8_t ssb_blocks, ResourceGrid& grid) {
  const std::optional<PdschEncoder> encoder = PdschEncoder::create(cell);
  if (!encoder) {
    throw std::invalid_argument("invalid cell");
  }
  const rt::RtScope scope;
  return encoder->encode(slot, pdu, tb, ssb_blocks, grid);
}

// Whether the PDSCH is sent, and that nothing is written if it is not.
inline testing::AssertionResult is_sent(const ConfigRequest& cell, const PdschPdu& pdu,
                                        uint8_t ssb_blocks = 0) {
  ResourceGrid grid = untouched_grid(cell.carrier_n_rb);
  const std::vector<uint8_t> tb = make_tb(pdu.tb_size_bytes);
  const bool sent = encode(cell, slot_of(1), pdu, tb, ssb_blocks, grid);
  const size_t written = count_written(grid);
  if (sent != (written != 0)) {
    throw std::logic_error("the result does not tell whether something was written");
  }
  return (sent ? testing::AssertionSuccess() : testing::AssertionFailure())
         << written << " resource elements written";
}

}  // namespace gstack::phy::test
