#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "common/result.h"
#include "common/rt/rt_path.h"
#include "common/types.h"

// GTP-U codec of the gNB and the UPF: TS 29.281 V17.5.0. It reads the datagram in place and never
// allocates. Clause numbers without a document are of TS 29.281.
namespace gstack::gtpu {

inline constexpr uint16_t kPort = 2152;  // 4.4.2

// Table 6.1-1. A received message may have any other value; it is then discarded without an answer
// (TS 29.060 V17.4.0 11.1.3).
enum class MessageType : uint8_t {
  echo_request = 1,
  echo_response = 2,
  error_indication = 26,
  supported_extension_headers_notification = 31,
  tunnel_status = 253,
  end_marker = 254,
  g_pdu = 255
};

// TS 38.415 V17.1.0 5.5.3.1
enum class PduType : uint8_t { dl = 0, ul = 1 };

// PDU Session Container (5.2.2.7, TS 38.415 5.5.2) without the fields for QoS monitoring and
// sequence numbers.
struct PduSessionInfo {
  PduType type = PduType::dl;
  uint8_t qfi = 0;             // 0 to 63
  bool rqi = false;            // DL only: reflective QoS indicator
  std::optional<uint8_t> ppi;  // DL only: paging policy indicator, 0 to 7
};

struct Message {
  MessageType type;
  uint32_t teid;
  uint32_t header_bytes;  // the rest is the T-PDU of a G-PDU or the information elements
  std::optional<uint16_t> sequence;
  std::optional<PduSessionInfo> session;
  // Not 0: type of an extension header that the receiver must understand and does not. The message,
  // a G-PDU or a request, is discarded and answered with a Supported Extension Headers Notification
  // (5.2.1); header_bytes and session are not valid.
  uint8_t unsupported_extension = 0;
};

// Errors, all without text: parse_error, malformed; unsupported, another protocol version, a PDU
// type of the future or, in a message that is not to be answered, an extension header as above.
GSTACK_RT Result<Message> parse(std::span<const uint8_t> datagram) noexcept;

struct ErrorIndication {
  uint32_t teid;                  // of the G-PDU that the peer does not know
  std::span<const uint8_t> peer;  // its destination address in network order, 4 or 16 octets
};
// elements: what follows the header of an Error Indication; the result points into it.
GSTACK_RT Result<ErrorIndication> parse_error_indication(
    std::span<const uint8_t> elements) noexcept;

// Header of a G-PDU on N3: PDU Session Container with nothing but the QFI, no sequence number.
inline constexpr size_t kGPduHeaderBytes = 16;
inline constexpr size_t kMaxTPduBytes = 0xFFFF - (kGPduHeaderBytes - 8);
GSTACK_RT void write_g_pdu_header(std::span<uint8_t, kGPduHeaderBytes> out, uint32_t teid,
                                  PduType type, uint8_t qfi, size_t t_pdu_bytes) noexcept;

// Whole datagrams. A response carries the sequence number of its request (clause 11).
GSTACK_RT std::array<uint8_t, 12> make_echo_request(uint16_t sequence) noexcept;
GSTACK_RT std::array<uint8_t, 14> make_echo_response(uint16_t sequence) noexcept;
GSTACK_RT std::array<uint8_t, 15> make_supported_extension_headers_notification() noexcept;
GSTACK_RT std::array<uint8_t, 8> make_end_marker(uint32_t teid) noexcept;
// teid and destination of the G-PDU without a tunnel; the address has 4 or 16 octets in network
// order. A G-PDU with TEID 0 is not answered (7.3.1).
GSTACK_RT StaticVector<uint8_t, 36> make_error_indication(
    uint32_t teid, std::span<const uint8_t> destination) noexcept;

}  // namespace gstack::gtpu
