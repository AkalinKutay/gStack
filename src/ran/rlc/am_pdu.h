#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "common/rt/rt_path.h"

// PDUs of RLC AM, TS 38.322 V17.4.0 6.2.2.4 and 6.2.2.5. They come from the air and may hold
// anything: nothing here reads beyond the span or keeps a reference to it.
namespace gstack::ran::rlc {

struct AmdHeader {
  uint32_t sn;
  bool poll;
  bool first, last;    // the data has the first, the last byte of the SDU
  uint16_t so;         // 0 if first
  uint8_t size_bytes;  // of the header
};
constexpr uint32_t amd_header_bytes(uint8_t sn_bits, bool first) noexcept {
  return (sn_bits == 18 ? 3U : 2U) + (first ? 0U : 2U);
}

// The D/C field of a PDU that is not empty.
GSTACK_RT constexpr bool is_data_pdu(std::span<const uint8_t> pdu) noexcept {
  return (pdu[0] & 0x80) != 0;
}

// nullopt: no data behind the header, an SO of 0 in a segment that is not the first one, or an SDU
// longer than the SO field can address (5.6.1).
GSTACK_RT std::optional<AmdHeader> read_amd_header(std::span<const uint8_t> pdu,
                                                   uint8_t sn_bits) noexcept;
// out holds amd_header_bytes() bytes at least. size_bytes is not read.
GSTACK_RT void write_amd_header(std::span<uint8_t> out, uint8_t sn_bits,
                                const AmdHeader& header) noexcept;

inline constexpr uint16_t kSoToEnd = 0xFFFF;  // SOend: to the last byte of the SDU (6.2.3.15)
inline constexpr uint32_t kMaxNackRange = 0xFF;

namespace detail {

// Last octet of a NACK_SN with its extension bits
inline constexpr uint8_t kE1Short = 0x08, kE2Short = 0x04, kE3Short = 0x02;
inline constexpr uint8_t kE1Long = 0x20, kE2Long = 0x10, kE3Long = 0x08;

constexpr uint16_t read16(const uint8_t* p) noexcept {
  return static_cast<uint16_t>(p[0] << 8 | p[1]);
}

}  // namespace detail

struct Nack {
  uint32_t sn;
  uint16_t range;             // SDUs from sn on; 1 without the NACK range field
  bool partial;               // SOstart and SOend are there
  uint16_t so_start, so_end;  // first byte in the first SDU, last byte in the last one
};

// Reads a STATUS PDU front to back. Copy it to read the same PDU twice.
class StatusReader {
 public:
  GSTACK_RT StatusReader(std::span<const uint8_t> pdu, uint8_t sn_bits) noexcept;

  GSTACK_RT uint32_t ack_sn() const noexcept { return ack_sn_; }
  // false: there is none left, or ok() has become false.
  GSTACK_RT bool next(Nack& out) noexcept;
  // false: not a STATUS PDU, it ends too early, or a NACK range of 0.
  GSTACK_RT bool ok() const noexcept { return ok_; }

 private:
  std::span<const uint8_t> pdu_;
  size_t at_ = 0;
  uint32_t ack_sn_ = 0;
  bool long_sn_;
  bool more_ = false;  // E1
  bool ok_ = false;
};

// Here, and with a way of its own for a single SDU: one PDU can hold thousands of NACKs, and then
// the loops around it take most of the time that RLC has.
inline bool StatusReader::next(Nack& out) noexcept {
  using detail::kE1Long, detail::kE2Long, detail::kE3Long;
  using detail::kE1Short, detail::kE2Short, detail::kE3Short;
  using detail::read16;
  if (!more_) {
    return false;
  }
  const std::span<const uint8_t> left = pdu_.subspan(at_);
  const size_t fixed = long_sn_ ? 3 : 2;
  if (left.size() < fixed) {
    more_ = ok_ = false;
    return false;
  }
  const uint32_t bits = left[fixed - 1];
  const uint32_t sn = long_sn_ ? uint32_t{read16(left.data())} << 2 | bits >> 6
                               : uint32_t{left[0]} << 4 | bits >> 4;
  const bool so = (bits & (long_sn_ ? kE2Long : kE2Short)) != 0;
  const bool range = (bits & (long_sn_ ? kE3Long : kE3Short)) != 0;
  if (!so && !range) {
    out = {.sn = sn, .range = 1, .partial = false, .so_start = 0, .so_end = kSoToEnd};
    at_ += fixed;
  } else {
    const size_t size = fixed + (so ? 4 : 0) + (range ? 1 : 0);
    if (left.size() < size || (range && left[size - 1] == 0)) {
      more_ = ok_ = false;
      return false;
    }
    out = {.sn = sn,
           .range = static_cast<uint16_t>(range ? left[size - 1] : 1),
           .partial = so,
           .so_start = so ? read16(&left[fixed]) : uint16_t{0},
           .so_end = so ? read16(&left[fixed + 2]) : kSoToEnd};
    at_ += size;
  }
  more_ = (bits & (long_sn_ ? kE1Long : kE1Short)) != 0;
  return true;
}

class StatusWriter {
 public:
  static constexpr uint32_t kHeaderBytes = 3;  // with either SN length
  static constexpr uint32_t bytes(uint8_t sn_bits, const Nack& nack) noexcept {
    return (sn_bits == 18 ? 3U : 2U) + (nack.partial ? 4U : 0U) + (nack.range > 1 ? 1U : 0U);
  }

  // out holds kHeaderBytes at least.
  GSTACK_RT StatusWriter(std::span<uint8_t> out, uint8_t sn_bits) noexcept;
  // false: it does not fit.
  GSTACK_RT bool add(const Nack& nack) noexcept;
  // Returns the size of the PDU.
  GSTACK_RT size_t finish(uint32_t ack_sn) noexcept;

 private:
  std::span<uint8_t> out_;
  size_t at_ = kHeaderBytes;
  uint8_t sn_bits_;
  uint8_t* e1_octet_;  // where the E1 of the element before the next one is
  uint8_t e1_bit_;
};

}  // namespace gstack::ran::rlc
