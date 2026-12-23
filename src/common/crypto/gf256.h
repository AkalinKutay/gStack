#pragma once

// GF(2^8) tables of AES and SNOW 3G, computed at compile time from their definitions.

#include <cstddef>
#include <cstdint>
#include <initializer_list>

namespace gstack::crypto::detail {

struct ByteTable {
  uint8_t v[256];
};
struct WordTable {
  uint32_t v[256];
};

// ETSI/SAGE SNOW 3G specification v1.1, 3.1.1. `poly` is the reduction polynomial without x^8.
consteval uint8_t mulx(uint8_t v, uint8_t poly) {
  return static_cast<uint8_t>((v << 1) ^ ((v & 0x80) != 0 ? poly : 0));
}

// SNOW 3G specification, 3.1.2.
consteval uint8_t mulx_pow(uint8_t v, unsigned exponent, uint8_t poly) {
  for (unsigned i = 0; i < exponent; ++i) {
    v = mulx(v, poly);
  }
  return v;
}

consteval uint8_t gf_mul(uint8_t a, uint8_t b, uint8_t poly) {
  uint8_t product = 0;
  for (unsigned bit = 0; bit < 8; ++bit) {
    if (((b >> bit) & 1) != 0) {
      product = static_cast<uint8_t>(product ^ a);
    }
    a = mulx(a, poly);
  }
  return product;
}

consteval uint8_t gf_pow(uint8_t x, unsigned exponent, uint8_t poly) {
  uint8_t power = 1;
  for (; exponent != 0; exponent >>= 1) {
    if ((exponent & 1) != 0) {
      power = gf_mul(power, x, poly);
    }
    x = gf_mul(x, x, poly);
  }
  return power;
}

inline constexpr uint8_t kRijndaelPoly = 0x1b;  // FIPS 197, 4.2
inline constexpr uint8_t kSqPoly = 0x69;        // SNOW 3G specification, 3.3.2 and annex 1.3

// FIPS 197, 5.1.1: inverse, then the affine transform. Also S_R of SNOW 3G (5.1).
consteval ByteTable make_rijndael_sbox() {
  ByteTable table{};
  for (unsigned x = 0; x < 256; ++x) {
    const unsigned inverse = gf_pow(static_cast<uint8_t>(x), 254, kRijndaelPoly);
    const unsigned twice = inverse | (inverse << 8);  // rotations read from a doubled byte
    table.v[x] = static_cast<uint8_t>(inverse ^ (twice >> 7) ^ (twice >> 6) ^ (twice >> 5) ^
                                      (twice >> 4) ^ 0x63);
  }
  return table;
}

// SNOW 3G specification, annex 1.3: the Dickson polynomial g49 plus 0x25.
consteval ByteTable make_sq_sbox() {
  ByteTable table{};
  for (unsigned x = 0; x < 256; ++x) {
    uint8_t sum = 0x25;
    for (const unsigned exponent : {1U, 9U, 13U, 15U, 33U, 41U, 45U, 47U, 49U}) {
      sum = static_cast<uint8_t>(sum ^ gf_pow(static_cast<uint8_t>(x), exponent, kSqPoly));
    }
    table.v[x] = sum;
  }
  return table;
}

// S-box followed by the MixColumns matrix, for the first byte of a column loaded little-endian; the
// other three bytes use the same table rotated by 8, 16 and 24 bits. S1 and S2 of SNOW 3G are the
// same operation on a word whose value has the least significant byte first.
consteval WordTable make_mix_table(const ByteTable& sbox, uint8_t poly) {
  WordTable table{};
  for (unsigned x = 0; x < 256; ++x) {
    const uint32_t s = sbox.v[x];
    const uint32_t s2 = mulx(sbox.v[x], poly);
    table.v[x] = s2 | (s << 8) | (s << 16) | ((s2 ^ s) << 24);
  }
  return table;
}

// MUL_alpha and DIV_alpha: SNOW 3G specification, 3.4.2 and 3.4.3. Exponents from the most
// significant byte down.
consteval WordTable make_alpha_table(unsigned e3, unsigned e2, unsigned e1, unsigned e0) {
  constexpr uint8_t kPoly = 0xa9;
  WordTable table{};
  for (unsigned x = 0; x < 256; ++x) {
    const auto c = static_cast<uint8_t>(x);
    table.v[x] = (uint32_t{mulx_pow(c, e3, kPoly)} << 24) |
                 (uint32_t{mulx_pow(c, e2, kPoly)} << 16) |
                 (uint32_t{mulx_pow(c, e1, kPoly)} << 8) | mulx_pow(c, e0, kPoly);
  }
  return table;
}

inline constexpr ByteTable kRijndaelSbox = make_rijndael_sbox();
inline constexpr ByteTable kSqSbox = make_sq_sbox();
inline constexpr WordTable kRijndaelMix = make_mix_table(kRijndaelSbox, kRijndaelPoly);
inline constexpr WordTable kSqMix = make_mix_table(kSqSbox, kSqPoly);
inline constexpr WordTable kMulAlpha = make_alpha_table(23, 245, 48, 239);
inline constexpr WordTable kDivAlpha = make_alpha_table(16, 39, 6, 64);

}  // namespace gstack::crypto::detail
