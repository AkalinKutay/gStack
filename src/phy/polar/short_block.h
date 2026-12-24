#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

#include "common/rt/rt_path.h"

// Channel coding of UCI of up to 11 bits, TS 38.212 V17.13.0 5.3.3 and 5.4.3. A value of K bits
// holds c_0 in the most significant of its K low bits.
namespace gstack::phy {

inline constexpr size_t kMaxShortBlockBits = 11;

// Placeholders of Tables 5.3.3.1-1 and 5.3.3.2-1 in the output of encode_one_or_two_bits().
inline constexpr uint8_t kPlaceholderX = 2;
inline constexpr uint8_t kPlaceholderY = 3;

// d_0 ... d_(N-1) for k = 1 (N = Q_m) or 2 bits (N = 3 Q_m): 0, 1 or a placeholder each. Returns N.
// d has room for 24 values. Used by the UE side.
[[nodiscard]] size_t encode_one_or_two_bits(uint32_t c, size_t k, size_t qm, uint8_t* d) noexcept;

// The (32, K) code for 3 to 11 bits, repeated or cut to e bits. f: first bit most significant, the
// unused bits of the last byte become 0. Used by the UE side.
void short_block_encode(uint32_t c, size_t k, size_t e, uint8_t* f) noexcept;

struct ShortBlockResult {
  uint32_t c;
  // Correlation |C| / sqrt(n * sum of y^2) of n LLRs y with the chosen codeword, 0 to 1; 0 without
  // any energy. For DTX detection (phy.md 3.4).
  float correlation;
};

// Most likely c for one or two bits. llr: e values after descrambling, positive for bit 0, the LLRs
// of the y placeholders already with the sign of c_0 (phy.md 3.3); those of x are not used. The
// correlation is that of the single LLRs: after adding up the repetitions of one bit it is
// always 1.
[[nodiscard]] GSTACK_RT ShortBlockResult decode_one_or_two_bits(std::span<const int8_t> llr,
                                                                size_t k, size_t qm) noexcept;

// Maximum likelihood decision among all 2^k codewords, k = 3 to 11. The correlation is that of the
// 32 LLRs after adding up repetitions.
[[nodiscard]] GSTACK_RT ShortBlockResult short_block_decode(std::span<const int8_t> llr,
                                                            size_t k) noexcept;

}  // namespace gstack::phy
