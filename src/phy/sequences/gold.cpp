#include "phy/sequences/gold.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <numbers>

#include "phy/sequences/gold_tables.h"

// Over GF(2), the square of a polynomial has the squares of its terms. A recurrence
// x(n + 31) = sum of x(n + i) therefore also holds with all distances times s, for every power of
// two s. Larger s means more new bits per step.
namespace gstack::phy {
namespace {

static_assert(std::endian::native == std::endian::little);

constexpr uint32_t kStateMask = (uint32_t{1} << 31) - 1;

// Sum of term(i) over the set bits i of the taps.
template <uint32_t kTaps, class Term>
constexpr uint64_t sum_over(Term term) noexcept {
  static_assert(kTaps < 16);
  uint64_t sum = 0;
  for (int i = 0; i < 4; ++i) {
    sum ^= (kTaps >> i & 1) != 0 ? term(i) : 0;
  }
  return sum;
}

// x(n), ..., x(n + 63) from the state x(n), ..., x(n + 30).
template <uint32_t kTaps>
constexpr uint64_t widen(uint32_t state) noexcept {
  uint64_t x = state;
  // The last tap reaches 28 bits beyond the known ones: 59 bits are right after the first pass.
  for (int pass = 0; pass < 2; ++pass) {
    x = state | sum_over<kTaps>([x](int i) { return x >> i; }) << 31;
  }
  return x;
}

// The state for position n from the one for position 0 of the jumps.
template <uint32_t kTaps>
uint32_t jump(const GoldJumps& jumps, uint32_t state, uint64_t n) noexcept {
  constexpr uint64_t kDigitMask = (uint64_t{1} << GoldJumps::kDigitBits) - 1;
  for (size_t level = 0; level == 0 || n != 0; ++level, n >>= GoldJumps::kDigitBits) {
    uint32_t power = jumps.power[level][n & kDigitMask];
    if (power == 1) {
      continue;
    }
    const uint64_t x = widen<kTaps>(state);
    uint64_t sum = 0;
    for (; power != 0; power &= power - 1) {
      sum ^= x >> std::countr_zero(power);
    }
    state = static_cast<uint32_t>(sum) & kStateMask;
  }
  return state;
}

struct States {
  uint32_t x1, x2;
};

States states_at(uint32_t c_init, uint64_t start) noexcept {
  GSTACK_ASSERT(c_init <= kStateMask);
  return {.x1 = jump<kGoldX1Taps>(kGoldX1Jumps, kGoldX1Start, start),
          .x2 = jump<kGoldX2Taps>(kGoldX2Jumps, c_init, start)};
}

using Words = std::array<uint64_t, 8>;

// x(n), ..., x(n + 511), first bit least significant.
template <uint32_t kTaps>
Words first_words(uint32_t state) noexcept {
  Words x;
  x[0] = widen<kTaps>(state);
  // s = 2: bit j is the sum of x(n + 2 + j + 2i). What lies beyond x[0] is in the first eight bits
  // of x[1] itself.
  const uint64_t head = sum_over<kTaps>([&x](int i) { return x[0] >> (2 + 2 * i); });
  x[1] = head ^ sum_over<kTaps>([head](int i) { return head << (62 - 2 * i); });
  // s = 4: bit j is the sum of x(n + 4 + j + 4i), n counted from two words before.
  for (size_t w = 2; w < x.size(); ++w) {
    x[w] = sum_over<kTaps>(
        [&x, w](int i) { return x[w - 2] >> (4 + 4 * i) | x[w - 1] << (60 - 4 * i); });
  }
  return x;
}

// First bit least significant to first bit most significant in every byte.
constexpr uint64_t reverse_in_bytes(uint64_t bits) noexcept {
  bits = (bits >> 1 & 0x5555555555555555) | (bits & 0x5555555555555555) << 1;
  bits = (bits >> 2 & 0x3333333333333333) | (bits & 0x3333333333333333) << 2;
  return (bits >> 4 & 0x0F0F0F0F0F0F0F0F) | (bits & 0x0F0F0F0F0F0F0F0F) << 4;
}

// The product of the two polynomials, a recurrence of order 62 for the sum c of both sequences.
constexpr uint64_t kProductTaps = [] {
  const auto times = [](uint64_t a, uint32_t taps) {
    return a << 31 ^ sum_over<15>([a, taps](int i) { return (taps >> i & 1) != 0 ? a << i : 0; });
  };
  return times(times(1, kGoldX1Taps), kGoldX2Taps) ^ (uint64_t{1} << 62);
}();
static_assert(kProductTaps == (uint64_t{1} << 33 | uint64_t{1} << 32 | 0b1110111));

constexpr size_t kSeed = sizeof(Words);
constexpr size_t kVector = 32;
constexpr size_t kHistory = 64 * kVector;  // enough for the widest recurrence, s = 8 * kVector
constexpr size_t kPiece = 6144;  // with the history a quarter of the L1 cache of an E core

// Bytes c[from], ..., c[to - 1] from the 62 * kBytes bytes before: s = 8 * kBytes, so there are no
// shifts, and the order of the bits in a byte does not matter. The nearest source is 29 * kBytes
// bytes away, which bounds the width of the vectors. A load that spans two vectors just stored has
// to wait until they have reached the cache; the distance therefore grows with the history, up to
// whole vectors, where every load is one earlier store.
template <size_t kBytes = 1>
void extend(uint8_t* c, size_t from, size_t to) noexcept {
  const size_t end = kBytes < kVector ? std::min(to, 128 * kBytes) : to;
  for (size_t i = from; i < end; ++i) {
    c[i] = static_cast<uint8_t>(c[i - 62 * kBytes] ^ c[i - 61 * kBytes] ^ c[i - 60 * kBytes] ^
                                c[i - 58 * kBytes] ^ c[i - 57 * kBytes] ^ c[i - 56 * kBytes] ^
                                c[i - 30 * kBytes] ^ c[i - 29 * kBytes]);
  }
  if constexpr (kBytes < kVector) {
    if (end < to) {
      extend<2 * kBytes>(c, end, to);
    }
  }
}

// Calls sink(piece, offset, size) for consecutive pieces of the packed sequence c(start), ...;
// n_bytes > 0.
template <class Sink>
void for_each_piece(uint32_t c_init, uint64_t start, size_t n_bytes, Sink sink) noexcept {
  const States states = states_at(c_init, start);
  const Words x1 = first_words<kGoldX1Taps>(states.x1);
  const Words x2 = first_words<kGoldX2Taps>(states.x2);
  // Not cleared: every byte is written before it is read.
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-member-init)
  alignas(kCacheLine) std::array<uint8_t, kHistory + kPiece> c;
  for (size_t w = 0; w < x1.size(); ++w) {
    const uint64_t word = reverse_in_bytes(x1[w] ^ x2[w]);
    std::memcpy(c.data() + w * sizeof(word), &word, sizeof(word));
  }

  const auto whole_vectors = [](size_t size) { return (size + kVector - 1) / kVector * kVector; };
  size_t size = std::min(n_bytes, c.size());
  if (size > kSeed) {
    extend(c.data(), kSeed, whole_vectors(size));
  }
  sink(c.data(), size_t{0}, size);
  for (size_t offset = size; offset < n_bytes; offset += size) {
    std::memcpy(c.data(), c.data() + kPiece, kHistory);
    size = std::min(n_bytes - offset, kPiece);
    extend<kVector>(c.data(), kHistory, kHistory + whole_vectors(size));
    sink(c.data() + kHistory, offset, size);
  }
}

// The bits of the last byte behind a sequence of n_bits bits.
constexpr uint8_t unused_bits(size_t n_bits) noexcept {
  return static_cast<uint8_t>(0xFFU >> ((n_bits + 7) % 8 + 1));
}

// 1 - 2b for the eight bits b of a byte, first bit most significant.
constexpr std::array<std::array<float, 8>, 256> kSigns = [] {
  std::array<std::array<float, 8>, 256> signs{};
  for (size_t byte = 0; byte < signs.size(); ++byte) {
    for (size_t i = 0; i < 8; ++i) {
      signs[byte][i] = (byte >> (7 - i) & 1) == 0 ? 1.0F : -1.0F;
    }
  }
  return signs;
}();

// scale * (1 - 2b) for the first n_values bits b.
void to_values(const uint8_t* c, size_t n_values, float scale, float* out) noexcept {
  const size_t whole = n_values / 8;
  for (size_t i = 0; i < whole; ++i) {
    // All eight before the first store, which could change kSigns for all the compiler knows; it
    // then uses one vector.
    std::array<float, 8> values{};
    for (size_t k = 0; k < values.size(); ++k) {
      values[k] = scale * kSigns[c[i]][k];
    }
    for (size_t k = 0; k < values.size(); ++k) {
      out[8 * i + k] = values[k];
    }
  }
  for (size_t i = 8 * whole; i < n_values; ++i) {
    out[i] = scale * kSigns[c[whole]][i % 8];
  }
}

}  // namespace

uint64_t gold_word(uint32_t c_init, uint32_t start) noexcept {
  const States states = states_at(c_init, start);
  return widen<kGoldX1Taps>(states.x1) ^ widen<kGoldX2Taps>(states.x2);
}

void gold_bits(uint32_t c_init, uint32_t start, size_t n_bits, uint8_t* out) noexcept {
  const size_t n_bytes = (n_bits + 7) / 8;
  if (n_bytes == 0) {
    return;
  }
  for_each_piece(c_init, start, n_bytes, [out](const uint8_t* c, size_t offset, size_t size) {
    std::memcpy(out + offset, c, size);
  });
  out[n_bytes - 1] &= static_cast<uint8_t>(~unused_bits(n_bits));
}

void gold_scramble(uint32_t c_init, uint32_t start, size_t n_bits, uint8_t* bits) noexcept {
  const size_t n_bytes = (n_bits + 7) / 8;
  if (n_bytes == 0) {
    return;
  }
  const uint8_t last = bits[n_bytes - 1];
  for_each_piece(c_init, start, n_bytes, [bits](const uint8_t* c, size_t offset, size_t size) {
    for (size_t i = 0; i < size; ++i) {
      bits[offset + i] ^= c[i];
    }
  });
  const uint8_t unused = unused_bits(n_bits);
  bits[n_bytes - 1] = static_cast<uint8_t>((bits[n_bytes - 1] & ~unused) | (last & unused));
}

void gold_qpsk(uint32_t c_init, uint32_t first, float amplitude, std::span<cf32> out) noexcept {
  if (out.empty()) {
    return;
  }
  const float scale = amplitude * (std::numbers::sqrt2_v<float> / 2);
  const size_t n_values = 2 * out.size();
  // A std::complex may be accessed as two floats.
  float* const values = reinterpret_cast<float*>(out.data());
  for_each_piece(c_init, uint64_t{2} * first, (n_values + 7) / 8,
                 [=](const uint8_t* c, size_t offset, size_t size) {
                   to_values(c, std::min(8 * size, n_values - 8 * offset), scale,
                             values + 8 * offset);
                 });
}

}  // namespace gstack::phy
