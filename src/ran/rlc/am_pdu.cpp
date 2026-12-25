#include "ran/rlc/am_pdu.h"

#include "common/types.h"

namespace gstack::ran::rlc {
namespace {

using detail::kE1Long, detail::kE2Long, detail::kE3Long;
using detail::kE1Short, detail::kE2Short, detail::kE3Short;
using detail::read16;

constexpr uint8_t kData = 0x80, kPoll = 0x40;             // D/C, P
constexpr uint8_t kNotFirst = 0x20, kNotLast = 0x10;      // the two bits of SI, table 6.2.3.4-1
constexpr uint8_t kCpt = 0x70;                            // 000: STATUS PDU
constexpr uint8_t kAckE1Short = 0x80, kAckE1Long = 0x02;  // octet 3 of a STATUS PDU

constexpr uint8_t low8(uint32_t value) noexcept { return static_cast<uint8_t>(value); }
void write16(uint8_t* p, uint16_t value) noexcept {
  p[0] = low8(uint32_t{value} >> 8);
  p[1] = low8(value);
}

}  // namespace

std::optional<AmdHeader> read_amd_header(std::span<const uint8_t> pdu, uint8_t sn_bits) noexcept {
  const bool long_sn = sn_bits == 18;
  const size_t fixed = amd_header_bytes(sn_bits, true);
  if (pdu.size() <= fixed) {
    return std::nullopt;
  }
  const uint32_t octet = pdu[0];
  AmdHeader header{
      .sn = long_sn ? (octet & 0x03U) << 16 | read16(&pdu[1]) : (octet & 0x0FU) << 8 | pdu[1],
      .poll = (octet & kPoll) != 0,
      .first = (octet & kNotFirst) == 0,
      .last = (octet & kNotLast) == 0,
      .so = 0,
      .size_bytes = static_cast<uint8_t>(fixed)};
  if (!header.first) {
    header.size_bytes = static_cast<uint8_t>(fixed + 2);
    if (pdu.size() <= header.size_bytes) {
      return std::nullopt;
    }
    header.so = read16(&pdu[fixed]);
    if (header.so == 0) {
      return std::nullopt;
    }
  }
  if (header.so + (pdu.size() - header.size_bytes) > 0xFFFF) {
    return std::nullopt;
  }
  return header;
}

void write_amd_header(std::span<uint8_t> out, uint8_t sn_bits, const AmdHeader& header) noexcept {
  const uint32_t size = amd_header_bytes(sn_bits, header.first);
  GSTACK_ASSERT(out.size() >= size);
  const auto octet =
      static_cast<uint8_t>(kData | (header.poll ? kPoll : 0) | (header.first ? 0 : kNotFirst) |
                           (header.last ? 0 : kNotLast));
  if (sn_bits == 18) {
    out[0] = static_cast<uint8_t>(octet | header.sn >> 16);
    write16(&out[1], static_cast<uint16_t>(header.sn));
  } else {
    out[0] = static_cast<uint8_t>(octet | header.sn >> 8);
    out[1] = low8(header.sn);
  }
  if (!header.first) {
    write16(&out[size - 2], header.so);
  }
}

// --- STATUS PDU ---------------------------------------------------------------------------------

StatusReader::StatusReader(std::span<const uint8_t> pdu, uint8_t sn_bits) noexcept
    : pdu_(pdu), long_sn_(sn_bits == 18) {
  if (pdu.size() < StatusWriter::kHeaderBytes || (pdu[0] & (kData | kCpt)) != 0) {
    return;
  }
  const uint32_t top = pdu[0] & 0x0FU;
  if (long_sn_) {
    ack_sn_ = top << 14 | uint32_t{pdu[1]} << 6 | uint32_t{pdu[2]} >> 2;
    more_ = (pdu[2] & kAckE1Long) != 0;
  } else {
    ack_sn_ = top << 8 | pdu[1];
    more_ = (pdu[2] & kAckE1Short) != 0;
  }
  at_ = StatusWriter::kHeaderBytes;
  ok_ = true;
}

StatusWriter::StatusWriter(std::span<uint8_t> out, uint8_t sn_bits) noexcept
    : out_(out),
      sn_bits_(sn_bits),
      e1_octet_(out.data() + 2),
      e1_bit_(sn_bits == 18 ? kAckE1Long : kAckE1Short) {
  GSTACK_ASSERT(out.size() >= kHeaderBytes);
  out_[2] = 0;
}

bool StatusWriter::add(const Nack& nack) noexcept {
  const uint32_t size = bytes(sn_bits_, nack);
  if (out_.size() - at_ < size) {
    return false;
  }
  uint8_t* const p = &out_[at_];
  const bool long_sn = sn_bits_ == 18;
  const bool range = nack.range > 1;
  uint8_t* const last = p + (long_sn ? 2 : 1);
  if (long_sn) {
    write16(p, static_cast<uint16_t>(nack.sn >> 2));
    *last =
        static_cast<uint8_t>(nack.sn << 6 | (nack.partial ? kE2Long : 0U) | (range ? kE3Long : 0U));
  } else {
    p[0] = low8(nack.sn >> 4);
    *last = static_cast<uint8_t>(nack.sn << 4 | (nack.partial ? kE2Short : 0U) |
                                 (range ? kE3Short : 0U));
  }
  if (nack.partial) {
    write16(last + 1, nack.so_start);
    write16(last + 3, nack.so_end);
  }
  if (range) {
    p[size - 1] = low8(nack.range);
  }
  *e1_octet_ = static_cast<uint8_t>(*e1_octet_ | e1_bit_);
  e1_octet_ = last;
  e1_bit_ = long_sn ? kE1Long : kE1Short;
  at_ += size;
  return true;
}

size_t StatusWriter::finish(uint32_t ack_sn) noexcept {
  if (sn_bits_ == 18) {
    out_[0] = low8(ack_sn >> 14);
    out_[1] = low8(ack_sn >> 6);
    out_[2] = static_cast<uint8_t>(out_[2] | (ack_sn & 0x3F) << 2);
  } else {
    out_[0] = low8(ack_sn >> 8);
    out_[1] = low8(ack_sn);
  }
  return at_;
}

}  // namespace gstack::ran::rlc
