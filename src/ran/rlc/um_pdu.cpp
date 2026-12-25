#include "ran/rlc/um_pdu.h"

#include "common/types.h"

namespace gstack::ran::rlc {
namespace {

constexpr uint8_t kNotFirst = 0x80, kNotLast = 0x40;  // the two bits of SI, table 6.2.3.4-1

constexpr uint8_t low8(uint32_t value) noexcept { return static_cast<uint8_t>(value); }

}  // namespace

std::optional<UmdHeader> read_umd_header(std::span<const uint8_t> pdu, uint8_t sn_bits) noexcept {
  if (pdu.empty()) {
    return std::nullopt;
  }
  const uint32_t octet = pdu[0];
  UmdHeader header{.sn = 0,
                   .first = (octet & kNotFirst) == 0,
                   .last = (octet & kNotLast) == 0,
                   .so = 0,
                   .size_bytes = 0};
  const uint32_t size = umd_header_bytes(sn_bits, header.first, header.last);
  if (pdu.size() <= size) {
    return std::nullopt;
  }
  header.size_bytes = static_cast<uint8_t>(size);
  if (!header.first || !header.last) {
    header.sn = sn_bits == 12 ? (octet & 0x0FU) << 8 | pdu[1] : octet & 0x3FU;
  }
  if (!header.first) {
    header.so = static_cast<uint16_t>(pdu[size - 2] << 8 | pdu[size - 1]);
    if (header.so == 0) {
      return std::nullopt;
    }
  }
  if (header.so + (pdu.size() - size) > 0xFFFF) {
    return std::nullopt;
  }
  return header;
}

void write_umd_header(std::span<uint8_t> out, uint8_t sn_bits, const UmdHeader& header) noexcept {
  const uint32_t size = umd_header_bytes(sn_bits, header.first, header.last);
  GSTACK_ASSERT(out.size() >= size);
  const auto si =
      static_cast<uint8_t>((header.first ? 0 : kNotFirst) | (header.last ? 0 : kNotLast));
  if (si == 0) {
    out[0] = 0;
    return;
  }
  if (sn_bits == 12) {
    out[0] = static_cast<uint8_t>(si | header.sn >> 8);
    out[1] = low8(header.sn);
  } else {
    out[0] = static_cast<uint8_t>(si | header.sn);
  }
  if (!header.first) {
    out[size - 2] = low8(uint32_t{header.so} >> 8);
    out[size - 1] = low8(header.so);
  }
}

}  // namespace gstack::ran::rlc
