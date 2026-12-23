#include "common/gtpu/gtpu.h"

#include <algorithm>

namespace gstack::gtpu {
namespace {

// Figure 5.1-1, octet 1.
constexpr uint8_t kVersionAndProtocol = 0xF0;  // the bits; version 1 and GTP give 0x30
constexpr uint8_t kGtpV1 = 0x30;
constexpr uint8_t kExtension = 0x04;
constexpr uint8_t kSequence = 0x02;
constexpr uint8_t kNPduNumber = 0x01;
constexpr size_t kMandatoryBytes = 8;
constexpr size_t kLongBytes = 12;  // with sequence number, N-PDU number and next extension type

// Figure 5.2.1-3
constexpr uint8_t kPduSessionContainer = 0x85;
// Figure 5.2.1-2, bit 8: an endpoint must understand the extension header.
constexpr uint8_t kComprehensionRequired = 0x80;

// Table 8.1-1
constexpr uint8_t kRecovery = 14;
constexpr uint8_t kTeidDataI = 16;
constexpr uint8_t kPeerAddress = 133;
constexpr uint8_t kExtensionHeaderTypeList = 141;
constexpr uint8_t kTlv = 0x80;  // figure 8.1-1

uint16_t load16(const uint8_t* in) noexcept { return static_cast<uint16_t>(in[0] << 8 | in[1]); }

uint32_t load32(const uint8_t* in) noexcept {
  return uint32_t{load16(in)} << 16 | uint32_t{load16(in + 2)};
}

void store16(uint8_t* out, size_t value) noexcept {
  out[0] = static_cast<uint8_t>(value >> 8);
  out[1] = static_cast<uint8_t>(value);
}

void store32(uint8_t* out, uint32_t value) noexcept {
  store16(out, value >> 16);
  store16(out + 2, value);
}

enum class Status : uint8_t { ok, malformed, unsupported };

// TS 38.415 5.5.2. in: at least 2 octets. A frame may be longer than its flags say: padding and
// fields of later releases follow.
Status read_session(std::span<const uint8_t> in, PduSessionInfo& out) noexcept {
  const auto flag = [&](size_t octet, int bit) { return (in[octet] >> bit & 1) != 0; };
  const auto field = [&](size_t octet, int bit, size_t bytes) {
    return flag(octet, bit) ? bytes : size_t{0};
  };
  out.qfi = static_cast<uint8_t>(in[1] & 0x3F);
  switch (in[0] >> 4) {
    case 0:  // QMP: time stamp; SNP, MSNP: sequence numbers; PPP: PPI
      if (in.size() < 2 + field(1, 7, 1) + field(0, 3, 8) + field(0, 2, 3) + field(0, 1, 4)) {
        return Status::malformed;
      }
      out.type = PduType::dl;
      out.rqi = flag(1, 6);
      if (flag(1, 7)) {
        out.ppi = static_cast<uint8_t>(in[2] >> 5);
      }
      return Status::ok;
    case 1:  // QMP: three time stamps; DL, UL and N3/N9 delay; SNP; New IE Flags
      out.type = PduType::ul;
      return in.size() < 2 + field(0, 3, 24) + field(0, 2, 4) + field(0, 1, 4) + field(0, 0, 3) +
                             field(1, 7, 4) + field(1, 6, 1)
                 ? Status::malformed
                 : Status::ok;
    default:
      return Status::unsupported;
  }
}

// body_bytes: what follows the first 8 octets.
void write_header(uint8_t* out, uint8_t flags, MessageType type, size_t body_bytes,
                  uint32_t teid) noexcept {
  out[0] = kGtpV1 | flags;
  out[1] = static_cast<uint8_t>(type);
  store16(out + 2, body_bytes);
  store32(out + 4, teid);
}

// Path management messages and the Error Indication: TEID 0 and S = 1 (5.1).
void write_signalling_header(std::span<uint8_t> datagram, MessageType type,
                             uint16_t sequence) noexcept {
  write_header(datagram.data(), kSequence, type, datagram.size() - kMandatoryBytes, 0);
  store16(datagram.data() + 8, sequence);
  store16(datagram.data() + 10, 0);
}

Status read(std::span<const uint8_t> datagram, Message& out) noexcept {
  if (datagram.size() < kMandatoryBytes) {
    return Status::malformed;
  }
  const uint8_t flags = datagram[0];
  if ((flags & kVersionAndProtocol) != kGtpV1) {
    return Status::unsupported;
  }
  // 9.1 refers to TS 29.060 11.1.2: any difference is an error.
  if (load16(&datagram[2]) != datagram.size() - kMandatoryBytes) {
    return Status::malformed;
  }
  out.type = static_cast<MessageType>(datagram[1]);
  out.teid = load32(&datagram[4]);
  out.header_bytes = kMandatoryBytes;
  if ((flags & (kExtension | kSequence | kNPduNumber)) == 0) {
    return Status::ok;
  }
  if (datagram.size() < kLongBytes) {
    return Status::malformed;
  }
  if ((flags & kSequence) != 0) {
    out.sequence = load16(&datagram[8]);
  }

  size_t at = kLongBytes;
  uint8_t type = (flags & kExtension) != 0 ? datagram[kLongBytes - 1] : uint8_t{0};
  // Every header takes at least 4 octets, so the chain ends with the datagram.
  while (type != 0) {
    if (at == datagram.size()) {
      return Status::malformed;
    }
    const size_t bytes = size_t{datagram[at]} * 4;
    if (bytes == 0 || bytes > datagram.size() - at) {
      return Status::malformed;
    }
    if (type == kPduSessionContainer) {
      if (!out.session) {
        const Status status =
            read_session(datagram.subspan(at + 1, bytes - 2), out.session.emplace());
        if (status != Status::ok) {
          return status;
        }
      }
    } else if ((type & kComprehensionRequired) != 0) {
      if (out.type != MessageType::g_pdu && out.type != MessageType::echo_request) {
        return Status::unsupported;
      }
      out.unsupported_extension = type;
      return Status::ok;
    }
    at += bytes;
    type = datagram[at - 1];
  }
  out.header_bytes = static_cast<uint32_t>(at);
  return Status::ok;
}

}  // namespace

// Fills the message where the caller will read it: copying what was just written octet by octet
// takes longer than the parsing.
Result<Message> parse(std::span<const uint8_t> datagram) noexcept {
  Result<Message> result(Message{});
  const Status status = read(datagram, result.value());
  if (status != Status::ok) {
    result = Error{status == Status::malformed ? Errc::parse_error : Errc::unsupported, {}};
  }
  return result;
}

// Clause 9.1 refers to TS 29.060 11.1.
Result<ErrorIndication> parse_error_indication(std::span<const uint8_t> elements) noexcept {
  std::optional<uint32_t> teid;
  std::span<const uint8_t> peer;
  uint8_t previous = 0;
  while (!elements.empty()) {
    const uint8_t type = elements[0];
    if (type < previous) {  // 11.1.10
      return Error{Errc::parse_error, {}};
    }
    previous = type;

    size_t head = 1;
    size_t length = 0;
    if ((type & kTlv) != 0) {
      head = type == kExtensionHeaderTypeList ? 2 : 3;  // figure 8.5-1: one octet of length
      if (elements.size() < head) {
        return Error{Errc::parse_error, {}};
      }
      length = head == 2 ? elements[1] : load16(&elements[1]);
    } else if (type == kTeidDataI) {
      length = 4;
    } else if (type == kRecovery) {
      length = 1;
    } else {
      // 11.1.9: the rest cannot be read, and the address would be there.
      return Error{Errc::parse_error, {}};
    }
    if (elements.size() - head < length) {
      return Error{Errc::parse_error, {}};
    }

    // 11.1.12: only the first element of a type counts.
    const std::span<const uint8_t> value = elements.subspan(head, length);
    if (type == kTeidDataI && !teid) {
      teid = load32(value.data());
    } else if (type == kPeerAddress && peer.empty()) {
      if (length != 4 && length != 16) {
        return Error{Errc::parse_error, {}};
      }
      peer = value;
    }
    elements = elements.subspan(head + length);
  }
  if (!teid || peer.empty()) {
    return Error{Errc::parse_error, {}};
  }
  return ErrorIndication{*teid, peer};
}

void write_g_pdu_header(std::span<uint8_t, kGPduHeaderBytes> out, uint32_t teid, PduType type,
                        uint8_t qfi, size_t t_pdu_bytes) noexcept {
  GSTACK_ASSERT(qfi <= 0x3F && t_pdu_bytes <= kMaxTPduBytes);
  write_header(out.data(), kExtension, MessageType::g_pdu,
               kGPduHeaderBytes - kMandatoryBytes + t_pdu_bytes, teid);
  store32(&out[8], kPduSessionContainer);  // sequence and N-PDU number are 0
  out[12] = 1;                             // unit: 4 octets
  out[13] = static_cast<uint8_t>(static_cast<uint8_t>(type) << 4);
  out[14] = qfi;
  out[15] = 0;  // no further extension header
}

std::array<uint8_t, 12> make_echo_request(uint16_t sequence) noexcept {
  std::array<uint8_t, 12> out{};
  write_signalling_header(out, MessageType::echo_request, sequence);
  return out;
}

std::array<uint8_t, 14> make_echo_response(uint16_t sequence) noexcept {
  std::array<uint8_t, 14> out{};
  write_signalling_header(out, MessageType::echo_response, sequence);
  out[12] = kRecovery;  // mandatory, its value is always 0 (7.2.2)
  return out;
}

std::array<uint8_t, 15> make_supported_extension_headers_notification() noexcept {
  std::array<uint8_t, 15> out{};
  // The receiver ignores the sequence number of this message and of the Error Indication (5.1).
  write_signalling_header(out, MessageType::supported_extension_headers_notification, 0);
  out[12] = kExtensionHeaderTypeList;
  out[13] = 1;
  out[14] = kPduSessionContainer;
  return out;
}

std::array<uint8_t, 8> make_end_marker(uint32_t teid) noexcept {
  std::array<uint8_t, 8> out{};
  write_header(out.data(), 0, MessageType::end_marker, 0, teid);
  return out;
}

StaticVector<uint8_t, 36> make_error_indication(uint32_t teid,
                                                std::span<const uint8_t> destination) noexcept {
  GSTACK_ASSERT(destination.size() == 4 || destination.size() == 16);
  StaticVector<uint8_t, 36> out;
  out.resize(20 + destination.size());
  write_signalling_header(out, MessageType::error_indication, 0);
  out[12] = kTeidDataI;
  store32(&out[13], teid);
  out[17] = kPeerAddress;
  store16(&out[18], destination.size());
  std::copy(destination.begin(), destination.end(), &out[20]);
  return out;
}

}  // namespace gstack::gtpu
