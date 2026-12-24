#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

#include "common/rt/rt_path.h"
#include "common/types.h"
#include "phy/common/cb_crc.h"
#include "phy/crc/polynomial.h"

// Transport block to code blocks, TS 38.212 V17.13.0 6.2.1-6.2.3 and 7.2.1-7.2.3. The whole coding
// chain for one TB of G coded bits:
//
//   const std::optional<LdpcSegmentation> s = segment(base_graph, tb_bytes, tbs_lbrm_bytes);
//   const LdpcRateMatching rm = rate_matching(*s, rv, qm);
//   const uint32_t tb_crc = crc(tb_crc_type(s->tb_bits), tb, s->tb_bits);
//   for (r = 0, at = 0; r < s->n_blocks; ++r, at += e) {
//     e = rate_matched_bits(g_bits, qm, s->n_blocks, r);
//     code_block(*s, tb, tb_crc, r, c);
//     encode(s->base_graph, s->lifting_size, transmitted_rows(rm, e), c, d);
//     rate_match(rm, d, e, g, at);
//   }
namespace gstack::phy {

inline constexpr size_t kMaxLdpcInfoBits = size_t{22} * 384;  // K of base graph 1

// The K input bits c of the encoder, the filler bits as 0. Bit i is bit 63 - i % 64 of word i / 64.
// Everything behind the last bit is 0; the encoder reads ahead there.
struct alignas(kCacheLine) LdpcInfoBits {
  std::array<uint64_t, kMaxLdpcInfoBits / 64 + 12> words;
};

// What all code blocks of a TB have in common; the names are those of LdpcJob.
struct LdpcSegmentation {
  uint32_t tb_bits;                 // A, without CRC
  uint8_t base_graph;               // 1 | 2
  uint8_t n_blocks;                 // C
  uint16_t lifting_size, n_cb;      // Z_c, N_cb
  uint16_t info_bits, filler_bits;  // K' = K - F with the CRC, F
  // Bits of the TB and its CRC in every code block. A multiple of 8 for all sizes of TS 38.214
  // V17.16.0 5.1.3.2; the decoder takes no other (LdpcJob).
  uint16_t out_bits;
  CbCrc crc;  // the last bits of every code block
};

// TS 38.212 V17.13.0 6.2.1, 7.2.1.
[[nodiscard]] constexpr CrcType tb_crc_type(uint32_t tb_bits) noexcept {
  return tb_bits > 3824 ? CrcType::Crc24A : CrcType::Crc16;
}

// TS 38.212 V17.13.0 6.2.2, 7.2.2, with the code rate R of the initial transmission, times 10240.
[[nodiscard]] constexpr uint8_t select_base_graph(uint32_t tb_bits,
                                                  uint32_t code_rate_x10240) noexcept {
  const bool second = tb_bits <= 292 || (tb_bits <= 3824 && 100 * code_rate_x10240 <= 67 * 10240) ||
                      4 * code_rate_x10240 <= 10240;
  return second ? 2 : 1;
}

// Code block segmentation of 5.2.2 and N_cb of 5.4.2.1. tbs_lbrm_bytes: TBS_LBRM, 0 for I_LBRM = 0.
// Empty if there is no such code: another base graph, no whole number of bits per code block, more
// than kMaxCb code blocks, or a TBS_LBRM so small that N_cb would cut off information bits or the
// parity bits of the first four rows.
[[nodiscard]] GSTACK_RT std::optional<LdpcSegmentation> segment(uint8_t base_graph,
                                                                uint32_t tb_bytes,
                                                                uint32_t tbs_lbrm_bytes) noexcept;

// Code block r with its CRC and filler bits. tb: tb_bits, first bit most significant; tb_crc: their
// parity bits.
GSTACK_RT void code_block(const LdpcSegmentation& segmentation, const uint8_t* tb, uint32_t tb_crc,
                          size_t r, LdpcInfoBits& c) noexcept;

}  // namespace gstack::phy
