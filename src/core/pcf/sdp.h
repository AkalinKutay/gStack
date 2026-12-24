#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

#include "common/result.h"

namespace gstack::core::pcf {

enum class SdpDirection : uint8_t { sendrecv, sendonly, recvonly, inactive };

// What the PCC rules need of one media section: the m= line and its b= and a= lines.
struct SdpMedia {
  uint16_t port = 0;       // 0: the stream is refused or removed (RFC 3264 5.1, 6)
  uint16_t rtcp_port = 0;  // 0: none left after port 65535
  bool rtcp_mux = false;
  std::optional<SdpDirection> direction;
  std::optional<uint32_t> rate_bps;        // RTP with its IPv4 and UDP headers
  std::optional<uint32_t> rs_bps, rr_bps;  // RFC 3556
};

// The text comes from the UE. parse_error: the m= line is malformed or not the only one. Every
// other line that is malformed, unknown or contradicted by another one counts as absent, so that a
// call does not fail for it (TS 29.214 V17.6.0 5.3.7 NOTE 2).
Result<SdpMedia> parse_sdp_media(std::string_view text);

}  // namespace gstack::core::pcf
