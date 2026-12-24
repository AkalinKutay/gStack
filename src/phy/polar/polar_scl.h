#pragma once

#include <cstddef>
#include <cstdint>

#include "common/rt/rt_path.h"
#include "phy/crc/polynomial.h"
#include "phy/polar/encoder.h"
#include "phy/polar/polar_scl_kernels.h"

namespace gstack::phy {

// CRC-aided successive cancellation list decoder with L = 8 paths (phy.md 4.2). It works on LLRs
// (A. Balatsoukas-Stimming et al., "LLR-Based Successive Cancellation List Decoding of Polar
// Codes", arXiv 1401.3753) and decides whole subcodes at once (S. A. Hashemi et al., "Fast and
// Flexible Successive-Cancellation List Decoders for Polar Codes", arXiv 1703.08208).
//
// An object is working memory only and keeps nothing between calls: one per thread. Results are the
// same on every path of GSTACK_SIMD.
class PolarSclDecoder {
 public:
  // llr: E values, positive for bit 0. Their scale is free: only the ratios count.
  // c: K bits, first bit most significant, CRC included; the unused bits of the last byte become 0.
  // Returns true if a path has a valid CRC, that is crc(type, c, K) = remainder, and gives the most
  // likely one of them. Otherwise c holds the most likely path, and zeros if all LLRs are 0. The
  // remainder is 0 except for a DCI (TS 38.212 V17.13.0 7.3.2), where it is the CRC24C of 24 ones,
  // K - 16 zeros and the 16 bits of the RNTI.
  [[nodiscard]] GSTACK_RT bool decode(const PolarCode& code, const int8_t* llr, CrcType type,
                                      uint32_t remainder, uint8_t* c) noexcept;

  // UCI part of a_bits >= 12 bits from its e_uci LLRs, TS 38.212 V17.13.0 6.3.1.2-6.3.1.5. a:
  // a_bits bits, first bit most significant, the unused bits of the last byte become 0. Returns
  // true if the CRC of every code block is valid; false also if the standard defines no code for
  // the sizes, then a is not written.
  [[nodiscard]] GSTACK_RT bool decode_uci(size_t a_bits, size_t e_uci, const int8_t* llr,
                                          uint8_t* a) noexcept;

 private:
  detail::PolarSclState state_;
};

}  // namespace gstack::phy
