#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>

// Strings of bits in 64-bit words, as the encoder and the rate matching use them: bit i is bit
// 63 - i % 64 of word i / 64. Internal to ldpc/.
namespace gstack::phy::detail {

// 64 bits from bit `at` on. Always reads the word behind them.
[[nodiscard]] constexpr uint64_t bits_at(const uint64_t* words, size_t at) noexcept {
  const uint64_t* const from = words + at / 64;
  const size_t left = at % 64;
  return from[0] << left | from[1] >> 1 >> (63 - left);
}

// Adds n bits of from, starting at bit `first`, to bits `at`, at + 1, ... of to. Bits that are 0
// before are thus set. Reads one word behind the last bit.
constexpr void add_bits(const uint64_t* from, size_t first, size_t n, uint64_t* to,
                        size_t at) noexcept {
  if (n == 0) {
    return;
  }
  uint64_t* const out = to + at / 64;
  const size_t skip = at % 64;
  const size_t head = std::min(n, 64 - skip);
  out[0] ^= (bits_at(from, first) & ~uint64_t{0} << (64 - head)) >> skip;

  const uint64_t* const in = from + (first + head) / 64;
  const size_t left = (first + head) % 64;
  const size_t words = (n - head) / 64;
  for (size_t i = 0; i < words; ++i) {
    out[1 + i] ^= in[i] << left | in[i + 1] >> 1 >> (63 - left);
  }
  if (const size_t rest = (n - head) % 64; rest != 0) {
    out[1 + words] ^= bits_at(in + words, left) & ~uint64_t{0} << (64 - rest);
  }
}

}  // namespace gstack::phy::detail
