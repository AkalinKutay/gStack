#pragma once

#include <cstddef>
#include <cstdint>

// Generator polynomials and arithmetic modulo them, for building constant tables at compile time.
// CudaL1 builds its tables from the same functions.
namespace gstack::phy {

enum class CrcType : uint8_t { Crc24A, Crc24B, Crc24C, Crc16, Crc11, Crc6 };

inline constexpr size_t kCrcTypeCount = 6;

struct CrcPolynomial {
  uint32_t low_terms;  // without D^length
  uint8_t length;      // number of parity bits
};

// TS 38.212 V17.13.0 5.1, in the order of CrcType.
inline constexpr CrcPolynomial kCrcPolynomials[kCrcTypeCount] = {
    {0x864CFB, 24},  // D^24+D^23+D^18+D^17+D^14+D^11+D^10+D^7+D^6+D^5+D^4+D^3+D+1
    {0x800063, 24},  // D^24+D^23+D^6+D^5+D+1
    {0xB2B117, 24},  // D^24+D^23+D^21+D^20+D^17+D^15+D^13+D^12+D^8+D^4+D^2+D+1
    {0x1021, 16},    // D^16+D^12+D^5+1
    {0x621, 11},     // D^11+D^10+D^9+D^5+1
    {0x21, 6},       // D^6+D^5+1
};

[[nodiscard]] constexpr uint8_t crc_length(CrcType type) noexcept {
  return kCrcPolynomials[static_cast<size_t>(type)].length;
}

// value * D^n modulo the generator polynomial; value has at most crc_length bits. D^n mod P is what
// a set bit adds to the remainder of a sequence if n bits follow it.
[[nodiscard]] constexpr uint32_t crc_shift(CrcType type, uint32_t value, size_t n) noexcept {
  const CrcPolynomial polynomial = kCrcPolynomials[static_cast<size_t>(type)];
  const uint32_t top = uint32_t{1} << (polynomial.length - 1);
  for (size_t i = 0; i < n; ++i) {
    const uint32_t reduced = (value & top) != 0 ? polynomial.low_terms : 0;
    value = ((value & (top - 1)) << 1) ^ reduced;
  }
  return value;
}

}  // namespace gstack::phy
