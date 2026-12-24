#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

#include "common/rt/rt_path.h"
#include "phy/ldpc/encoder.h"
#include "phy/ldpc/segmentation.h"

// Rate matching of LDPC code blocks and its inverse, TS 38.212 V17.13.0 5.4.2.
namespace gstack::phy {

// E of one code block that has all resource elements of a slot: 256QAM, 14 symbols, the 106 PRBs of
// 40 MHz (phy.md 1.2).
inline constexpr size_t kMaxRateMatchedBits = size_t{8} * 14 * 12 * 106;

// Positions of the circular buffer: 0 to n_cb - 1, transmission starts at k0 and leaves out the
// filler bits [filler_begin, filler_end).
struct LdpcRateMatching {
  uint8_t base_graph;
  uint8_t qm;
  uint16_t lifting_size;
  uint16_t n_cb;
  uint16_t filler_begin, filler_end;
  uint16_t k0;
};

// rv: 0 to 3; qm: Q_m = 2, 4, 6 or 8. The same for all code blocks of the TB.
[[nodiscard]] GSTACK_RT LdpcRateMatching rate_matching(const LdpcSegmentation& segmentation,
                                                       uint8_t rv, uint8_t qm) noexcept;

// E_r of code block r of 5.4.2.1 without CBGTI. g_bits: G, a multiple of re_bits = N_L Q_m.
[[nodiscard]] constexpr uint32_t rate_matched_bits(uint32_t g_bits, uint32_t re_bits,
                                                   uint32_t n_blocks, uint32_t r) noexcept {
  const uint32_t n_re = g_bits / re_bits;
  // The last n_re mod C code blocks get one resource element more.
  return re_bits * (n_re / n_blocks + (r + n_re % n_blocks >= n_blocks ? 1 : 0));
}

// Rows of the base graph with a parity bit among the e bits of one transmission, and the core rows:
// received_rows() for this transmission. PUSCH calls it with the largest E_r of the TB
// (phy.md 4.1).
[[nodiscard]] GSTACK_RT uint64_t transmitted_rows(const LdpcRateMatching& rm, uint32_t e) noexcept;

// Bit selection and interleaving. The e bits f go to positions at, at + 1, ... of g, first bit most
// significant. The bits before them keep their values, the rest of the last byte becomes 0. e is a
// multiple of Q_m, at most kMaxRateMatchedBits.
GSTACK_RT void rate_match(const LdpcRateMatching& rm, const LdpcCodedBits& d, size_t e, uint8_t* g,
                          size_t at) noexcept;

// The inverse for LLRs, positive for bit 0, with HARQ combining. f: the E LLRs of the code block
// after descrambling, a multiple of Q_m, at most kMaxRateMatchedBits. llr: n_cb values, those of
// the filler bits are and stay 0. Every LLR of f is added to its position in the order of
// transmission, saturating to [-128, 127] each time; that order counts if E is so large that bits
// are repeated. new_data: llr is cleared before.
GSTACK_RT void rate_dematch(const LdpcRateMatching& rm, std::span<const int8_t> f, bool new_data,
                            int8_t* llr) noexcept;

}  // namespace gstack::phy
