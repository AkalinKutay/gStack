#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "common/rt/rt_path.h"
#include "common/types.h"
#include "ran/api/ue_config.h"
#include "ran/mac/tables/mcs.h"

// Transport block sizes, TS 38.214 V17.16.0 5.1.3.2 and 6.1.4.2, and what TS 38.212 V17.13.0
// derives from them. L1 checks the size and the base graph of every new TB against its own
// calculation (phy.md 2.3), so the arithmetic is exact. Sizes are in bits, as in the standard, and
// always whole bytes.
namespace gstack::ran {

inline constexpr size_t kMaxCarrierPrb = 106;  // 40 MHz at 30 kHz

// N'_RE: resource elements of one PRB that carry data, without xOverhead (phy.md 2.3). DMRS
// configuration type 1: a CDM group without data takes 6 of them in every DMRS symbol.
GSTACK_RT constexpr uint32_t data_re_per_prb(uint32_t n_symbols, uint32_t n_dmrs_symbols,
                                             uint32_t n_cdm_groups_no_data) noexcept {
  return 12 * n_symbols - 6 * n_cdm_groups_no_data * n_dmrs_symbols;
}

// The code rate must not be 0.
GSTACK_RT uint32_t tbs(uint32_t data_re_per_prb, uint32_t n_prb, ModCod modcod,
                       uint32_t n_layers = 1) noexcept;

// TBS_LBRM, TS 38.212 5.4.2.1. n_prb: the largest BWP of the carrier; n_layers: maxMIMO-Layers,
// in DL at most 4; qam_order: 8 if the UE has the 256QAM table in any BWP, else 6.
uint32_t tbs_lbrm(uint32_t n_prb, uint32_t n_layers, uint8_t qam_order) noexcept;

// 1 | 2, TS 38.212 6.2.2, 7.2.2; code rate of the initial transmission.
GSTACK_RT uint8_t ldpc_base_graph(uint32_t tbs_bits, uint32_t code_rate_x10240) noexcept;

// C of TS 38.212 5.2.2, with the CRC of 6.2.1 and 7.2.1.
GSTACK_RT uint32_t n_code_blocks(uint32_t tbs_bits, uint8_t base_graph) noexcept;

// Every TB size with one layer where the DMRS symbols carry no data, which holds for all PDSCH and
// PUSCH of ran-protocols.md 2.4. Built once at start-up; 160 KB.
class TbsTable {
 public:
  static constexpr size_t kMaxDataSymbols = 13;

  TbsTable() noexcept;

  // TB sizes in bytes for 1, 2, ... kMaxCarrierPrb PRBs; they never fall, so the smallest PRB count
  // for a number of bytes is a binary search. mcs: at most max_mcs(); n_data_symbols: 1-13.
  GSTACK_RT std::span<const uint16_t, kMaxCarrierPrb> by_prb(McsTable table, uint8_t mcs,
                                                             size_t n_data_symbols) const noexcept {
    GSTACK_ASSERT(mcs <= max_mcs(table) && n_data_symbols - 1 < kMaxDataSymbols);
    return bytes_[static_cast<size_t>(table)][mcs][n_data_symbols - 1];
  }
  GSTACK_RT uint32_t bytes(McsTable table, uint8_t mcs, size_t n_data_symbols,
                           size_t n_prb) const noexcept {
    GSTACK_ASSERT(n_prb - 1 < kMaxCarrierPrb);
    return by_prb(table, mcs, n_data_symbols)[n_prb - 1];
  }

 private:
  using ByPrb = std::array<uint16_t, kMaxCarrierPrb>;
  std::array<std::array<std::array<ByPrb, kMaxDataSymbols>, 29>, 2> bytes_{};
};

}  // namespace gstack::ran
