#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "common/rt/rt_path.h"

// PDUs of RLC UM, TS 38.322 V17.4.0 6.2.2.3. They come from the air and may hold anything: nothing
// here reads beyond the span or keeps a reference to it.
namespace gstack::ran::rlc {

struct UmdHeader {
  uint32_t sn;         // only of a segment: a complete SDU has none
  bool first, last;    // the data has the first, the last byte of the SDU
  uint16_t so;         // 0 if first
  uint8_t size_bytes;  // of the header
};
constexpr uint32_t umd_header_bytes(uint8_t sn_bits, bool first, bool last) noexcept {
  return first && last ? 1U : (sn_bits == 12 ? 2U : 1U) + (first ? 0U : 2U);
}

// nullopt: no data behind the header, an SO of 0 in a segment that is not the first one, or an SDU
// longer than the SO field can address (5.6.1).
GSTACK_RT std::optional<UmdHeader> read_umd_header(std::span<const uint8_t> pdu,
                                                   uint8_t sn_bits) noexcept;
// out holds umd_header_bytes() bytes at least. size_bytes is not read.
GSTACK_RT void write_umd_header(std::span<uint8_t> out, uint8_t sn_bits,
                                const UmdHeader& header) noexcept;

}  // namespace gstack::ran::rlc
