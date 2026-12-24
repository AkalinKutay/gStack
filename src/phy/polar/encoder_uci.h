#pragma once

#include <cstddef>
#include <cstdint>

#include "common/rt/rt_path.h"
#include "phy/crc/polynomial.h"
#include "phy/polar/encoder.h"

namespace gstack::phy {

// Code blocks of a UCI part of a_bits >= 12 bits that gets e_uci bits after rate matching:
// TS 38.212 V17.13.0 5.2.1, 6.3.1.2.1, 6.3.1.4.1.
struct UciPolarLayout {
  uint8_t code_blocks;
  CrcType crc;
  uint8_t filler_bits;  // zeros in front of the first block
  uint16_t k;           // of every block, CRC included
  size_t e;             // of every block; e_uci % code_blocks zeros follow the last one (6.3.1.5)
};

[[nodiscard]] constexpr UciPolarLayout uci_polar_layout(size_t a_bits, size_t e_uci) noexcept {
  const size_t blocks = (a_bits >= 360 && e_uci >= 1088) || a_bits >= 1013 ? 2 : 1;
  const CrcType crc = a_bits <= 19 ? CrcType::Crc6 : CrcType::Crc11;
  const size_t per_block = (a_bits + blocks - 1) / blocks;
  return {.code_blocks = static_cast<uint8_t>(blocks),
          .crc = crc,
          .filler_bits = static_cast<uint8_t>(per_block * blocks - a_bits),
          .k = static_cast<uint16_t>(per_block + crc_length(crc)),
          .e = e_uci / blocks};
}

inline constexpr size_t kMinPolarUciBits = 12;
inline constexpr size_t kMaxPolarUciBits = 1706;  // TS 38.212 V17.13.0 5.2.1

// CRC attachment to code block concatenation, TS 38.212 V17.13.0 6.3.1.2-6.3.1.5. a: a_bits bits,
// g: e_uci bits, both first bit most significant. Returns false if the standard defines no code for
// the sizes. The UE side of the link: used by the test UE and the tests.
[[nodiscard]] bool uci_polar_encode(const uint8_t* a, size_t a_bits, size_t e_uci,
                                    uint8_t* g) noexcept;

// Copies count bits between sequences whose first bit is the most significant one of byte 0; the
// other bits of to do not change.
GSTACK_RT void copy_bits(const uint8_t* from, size_t from_bit, uint8_t* to, size_t to_bit,
                         size_t count) noexcept;

}  // namespace gstack::phy
