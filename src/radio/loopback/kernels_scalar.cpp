#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>

#include "radio/loopback/kernels.h"

namespace gstack::radio {
namespace {

int32_t half_of(int shift) noexcept { return shift == 0 ? 0 : 1 << (shift - 1); }

// A sum beyond 32 bits needs a fading peak far outside of the distribution. It may then wrap, but
// must not be undefined.
int32_t add_wrapping(int32_t a, int32_t b) noexcept {
  return static_cast<int32_t>(static_cast<uint32_t>(a) + static_cast<uint32_t>(b));
}

void add_scaled(const Block& x, const Factor& f, BlockSum& sum) noexcept {
  const int32_t half = half_of(f.shift);
  for (size_t k = 0; k < kBlockSamples; ++k) {
    const int32_t i = x[k].i, q = x[k].q;
    sum.i[k] = add_wrapping(sum.i[k], (i * f.re - q * f.im + half) >> f.shift);
    sum.q[k] = add_wrapping(sum.q[k], (i * f.im + q * f.re + half) >> f.shift);
  }
}

void add_turning(const Block& x, const Factor& f, const Block& turn, BlockSum& sum) noexcept {
  const int32_t half = half_of(f.shift), turn_half = half_of(kTurnBits);
  for (size_t k = 0; k < kBlockSamples; ++k) {
    const int32_t re = (f.re * turn[k].i - f.im * turn[k].q + turn_half) >> kTurnBits;
    const int32_t im = (f.re * turn[k].q + f.im * turn[k].i + turn_half) >> kTurnBits;
    const int32_t i = x[k].i, q = x[k].q;
    sum.i[k] = add_wrapping(sum.i[k], (i * re - q * im + half) >> f.shift);
    sum.q[k] = add_wrapping(sum.q[k], (i * im + q * re + half) >> f.shift);
  }
}

void add_noise(const RandomState& random, const NoiseTables& tables, int shift,
               BlockSum& sum) noexcept {
  const int32_t half = half_of(shift);
  RandomState s = random;
  for (size_t k = 0; k < kBlockSamples; ++k) {
    const size_t l = k % kLanes;
    const uint32_t word = std::rotl(s[0][l] + s[3][l], 7) + s[0][l];
    const uint32_t shifted = s[1][l] << 9;
    s[2][l] ^= s[0][l];
    s[3][l] ^= s[1][l];
    s[1][l] ^= s[2][l];
    s[0][l] ^= s[3][l];
    s[2][l] ^= shifted;
    s[3][l] = std::rotl(s[3][l], 11);

    // Odd numbers below 2^23: exact as float, so no rounding mode matters.
    const uint32_t uniform = word % (1U << kRadiusBits) * 2 + 1;
    const uint32_t step = (std::bit_cast<uint32_t>(static_cast<float>(uniform)) >> 15) - 127 * 256;
    const int32_t radius = tables.radius[step];
    const cs16 angle = tables.angle[word >> kRadiusBits];
    sum.i[k] = add_wrapping(sum.i[k], (radius * angle.i + half) >> shift);
    sum.q[k] = add_wrapping(sum.q[k], (radius * angle.q + half) >> shift);
  }
}

void round(const BlockSum& sum, cs16* out) noexcept {
  constexpr int32_t kMin = std::numeric_limits<int16_t>::min();
  constexpr int32_t kMax = std::numeric_limits<int16_t>::max();
  for (size_t k = 0; k < kBlockSamples; ++k) {
    out[k].i = static_cast<int16_t>(std::clamp(add_wrapping(sum.i[k], 128) >> 8, kMin, kMax));
    out[k].q = static_cast<int16_t>(std::clamp(add_wrapping(sum.q[k], 128) >> 8, kMin, kMax));
  }
}

}  // namespace

const ChannelKernels channel_kernels_scalar = {add_scaled, add_turning, add_noise, round};

}  // namespace gstack::radio
