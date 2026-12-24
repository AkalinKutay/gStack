#pragma once

// Where the symbols and the DM-RS of a PDSCH go. Internal to PdschEncoder and its tests.

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "common/rt/rt_path.h"
#include "phy/api/messages.h"
#include "phy/common/limits.h"
#include "phy/common/resource_grid.h"

namespace gstack::phy::detail {

// Scrambling of the only codeword, TS 38.211 V17.11.0 7.3.1.1. n_id: 0 to 1023.
GSTACK_RT constexpr uint32_t pdsch_c_init(uint32_t rnti, uint32_t n_id) noexcept {
  return rnti << 15 | n_id;
}

// DM-RS symbols of mapping type A with single-symbol DM-RS, bit l for symbol l of the slot; 0 where
// the standard has none. TS 38.211 V17.11.0 7.4.1.1.2, Table 7.4.1.1.2-3; l_1 is 11, because the
// cell has no LTE CRS. first: l_0; additional: dmrs-AdditionalPosition, pos0 to pos3; end: l_d, the
// first symbol behind the PDSCH.
GSTACK_RT uint16_t dmrs_symbols(uint32_t first, uint32_t additional, uint32_t end) noexcept;

// VRB to PRB of the BWP, TS 38.211 V17.11.0 7.3.1.6 (phy.md 2.3).
class VrbToPrb {
 public:
  GSTACK_RT explicit VrbToPrb(const PdschPdu& pdu) noexcept;

  uint32_t n_vrb() const noexcept { return n_vrb_; }
  // vrb: below n_vrb().
  GSTACK_RT uint32_t operator()(uint32_t vrb) const noexcept {
    // All bundles but the first and the last one, which stay where they are, have the same size.
    const uint32_t from = (vrb + cut_) / bundle_size_;
    const uint32_t to = from == last_bundle_ ? from : from % 2 * columns_ + from / 2;
    return first_prb_ + vrb + (to - from) * bundle_size_;
  }

 private:
  uint32_t n_vrb_, first_prb_;
  uint32_t bundle_size_ = 1;
  uint32_t cut_ = 0;          // RBs that the first bundle lacks
  uint32_t last_bundle_ = 0;  // without interleaving, everything is one bundle
  uint32_t columns_ = 0;      // C
};

struct PdschCell {
  uint16_t offset_to_carrier;    // CRB of the first RB of the grid
  uint8_t dmrs_type_a_position;  // 2 | 3
  // RBs of the grid with a subcarrier of the SS/PBCH blocks.
  uint16_t ssb_begin, ssb_end;
};

// The REs of one PDSCH.
class PdschResources {
 public:
  // Not cleared: init() writes all that the other functions read.
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-member-init,modernize-use-equals-default)
  PdschResources() noexcept {}

  // False if the standard does not define the allocation, if it leaves the BWP or the grid, if it
  // meets an SS/PBCH block that it may not meet, or if REs of the DM-RS are not available.
  // ssb_blocks: bit i for block i in this slot. n_rb: of the grid, at most kMaxCarrierRb.
  [[nodiscard]] GSTACK_RT bool init(const PdschPdu& pdu, const PdschCell& cell, uint8_t ssb_blocks,
                                    uint32_t n_rb) noexcept;

  uint32_t n_re() const noexcept { return n_re_; }          // that carry data: G / Q_m
  uint32_t tbs_n_re() const noexcept { return tbs_n_re_; }  // N_RE of TS 38.214 5.1.3.2

  // d(0), d(1), ... in the order of TS 38.211 V17.11.0 7.3.1.5. bits: G scrambled bits.
  GSTACK_RT void write_data(uint8_t qam_order, const uint8_t* bits, float amplitude,
                            ResourceGrid& grid) const noexcept;
  // amplitude: of the data; the DM-RS are stronger if they have the symbol for themselves.
  GSTACK_RT void write_dmrs(uint32_t slot, uint32_t n_id, uint32_t n_scid, float amplitude,
                            ResourceGrid& grid) const noexcept;

 private:
  struct Run {
    uint16_t begin, end;  // RBs of the grid
  };

  bool add_vrbs(const PdschPdu& pdu, uint32_t first_rb, uint32_t n_rb) noexcept;
  bool add_ssb(const PdschPdu& pdu, const PdschCell& cell, uint8_t ssb_blocks) noexcept;
  void close(uint32_t begin, uint32_t end, uint32_t symbols, uint32_t res) noexcept;
  bool is_dmrs_free() const noexcept;
  std::span<const Run> runs() const noexcept { return std::span(runs_).first(n_runs_); }
  bool is_dmrs_symbol(size_t l) const noexcept { return (dmrs_symbols_ >> l & 1) != 0; }
  bool has_closed(size_t l) const noexcept { return (closed_symbols_ >> l & 1) != 0; }
  // Calls write(l, begin, end, res) for stretches of RBs with the same REs for data, in the order
  // of the symbols d(i).
  template <class Write>
  void for_each_stretch(const Write& write) const noexcept;

  std::array<Run, kMaxCarrierRb> runs_;  // consecutive PRBs, in the order of their VRBs
  size_t n_runs_ = 0;
  uint32_t n_prb_ = 0;
  uint32_t n_rb_ = 0;            // of the grid
  uint32_t reference_rb_ = 0;    // CRB with r(0) of the DM-RS
  uint32_t offset_to_crb_ = 0;   // CRB of RB 0 of the grid
  uint32_t symbols_ = 0;         // bit l: symbol l of the slot
  uint32_t dmrs_symbols_ = 0;    // the same
  uint32_t dmrs_res_ = 0;        // subcarriers of an RB without data in these symbols
  uint32_t closed_symbols_ = 0;  // symbols with a row in closed_
  uint32_t n_re_ = 0;
  uint32_t tbs_n_re_ = 0;
  // Subcarriers that are not available, by symbol and RB of the grid; only the rows of
  // closed_symbols_ have a value.
  std::array<std::array<uint16_t, kMaxCarrierRb>, kSymbolsPerSlot> closed_;
};

}  // namespace gstack::phy::detail
