#pragma once

// Valid PuschPdus for the tests.

#include <algorithm>
#include <array>
#include <cstdint>
#include <initializer_list>

#include "phy/api/messages.h"
#include "phy/common/tb_size.h"
#include "phy/ldpc/segmentation.h"
#include "phy/uplink/pusch_grant.h"

namespace gstack::phy::test {

constexpr uint16_t mask(std::initializer_list<unsigned> symbols) {
  unsigned m = 0;
  for (const unsigned l : symbols) {
    m |= 1U << l;
  }
  return static_cast<uint16_t>(m);
}

// 20 MHz at CRB 5.
inline constexpr PuschCell kCell = {
    .offset_to_carrier = 5, .carrier_n_rb = 51, .dmrs_type_a_position = 2, .ul_harq_processes = 16};
inline constexpr PuschCell kCell40 = {.offset_to_carrier = 5,
                                      .carrier_n_rb = 106,
                                      .dmrs_type_a_position = 2,
                                      .ul_harq_processes = 16};

struct PduOptions {
  uint16_t start_vrb = 0, n_rb = 10;
  uint8_t qam_order = 4;
  uint16_t code_rate_x10240 = 4900;
  uint8_t start_symbol = 0, n_symbols = 14;
  uint16_t dmrs_symbol_mask = mask({2, 11});
  uint8_t n_cdm_groups_no_data = 2;
  PuschUci uci = {0, 0, 0, 9, 6, 6, 3};
  uint16_t carrier_n_rb = 51;
};

// A new TB on DM-RS port 0, whose size follows from the rest: TS 38.214 V17.16.0 6.1.4.2.
inline PuschPdu make_pdu(const PduOptions& options) {
  PuschPdu pdu{};
  pdu.handle = 99;
  pdu.rnti = 0x4601;
  pdu.harq_id = 5;
  pdu.new_data = true;
  pdu.bwp_start_crb = 5;
  pdu.bwp_size = options.carrier_n_rb;
  pdu.qam_order = options.qam_order;
  pdu.code_rate_x10240 = options.code_rate_x10240;
  pdu.data_scrambling_id = 500;
  pdu.dmrs_symbol_mask = options.dmrs_symbol_mask;
  pdu.dmrs_type = kDmrsType1;
  pdu.dmrs_scrambling_id = 501;
  pdu.n_cdm_groups_no_data = options.n_cdm_groups_no_data;
  pdu.dmrs_ports = 1;
  pdu.freq.type = kFreqAllocRange;
  pdu.freq.start_vrb = options.start_vrb;
  pdu.freq.n_vrb = options.n_rb;
  pdu.start_symbol = options.start_symbol;
  pdu.n_symbols = options.n_symbols;
  pdu.uci = options.uci;

  uint32_t re_per_rb = 0;
  for (uint32_t l = options.start_symbol; l < uint32_t{options.start_symbol} + options.n_symbols;
       ++l) {
    const bool dmrs = (options.dmrs_symbol_mask >> l & 1) != 0;
    re_per_rb += !dmrs ? 12U : options.n_cdm_groups_no_data == 1 ? 6U : 0U;
  }
  const uint32_t bits = expected_tb_bits(std::min(re_per_rb, kMaxTbsRePerPrb) * options.n_rb,
                                         options.code_rate_x10240, options.qam_order);
  pdu.tb_size_bytes = bits / 8;
  pdu.ldpc_base_graph = select_base_graph(bits, options.code_rate_x10240);
  return pdu;
}

// PUSCHs of a few resource blocks with the lowest MCS, where L1 has the fewest pilots, each on a
// carrier of its own width.
struct NarrowPusch {
  const char* name;
  uint16_t n_rb;
  uint16_t dmrs_symbol_mask;
};
inline constexpr std::array<NarrowPusch, 5> kNarrowPuschs = {{
    {"rb1", 1, mask({2, 11})},
    {"rb2", 2, mask({2, 11})},
    {"rb4", 4, mask({2, 11})},
    {"rb6", 6, mask({2, 11})},
    // 56 bits on 2 resource blocks (ran-protocols.md 2.6); the RAR implies pos2 (phy.md 3.3).
    {"msg3", 2, mask({2, 7, 11})},
}};
inline PuschCell cell_of(const NarrowPusch& c) {
  return {.offset_to_carrier = 5,
          .carrier_n_rb = c.n_rb,
          .dmrs_type_a_position = 2,
          .ul_harq_processes = 16};
}
inline PuschPdu pdu_of(const NarrowPusch& c) {
  return make_pdu({.n_rb = c.n_rb,
                   .qam_order = 2,
                   .code_rate_x10240 = 1200,
                   .dmrs_symbol_mask = c.dmrs_symbol_mask,
                   .carrier_n_rb = c.n_rb});
}

}  // namespace gstack::phy::test
