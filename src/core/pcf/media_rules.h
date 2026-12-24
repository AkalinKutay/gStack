#pragma once

#include <cstdint>
#include <optional>
#include <vector>

#include "core/pcf/api.h"

namespace gstack::core::pcf {

// One service data flow of a media component; RTP and RTCP share it with rtcp-mux.
struct MediaRule {
  bool rtcp = false;
  BitRates rate;  // MBR and GBR
  GateStatus gate;
  SdfFilter ul, dl;
};

// TS 29.513 V17.14.0 Table 7.3.3-1; empty for media without a GBR flow, which cannot be permitted.
std::optional<uint8_t> five_qi(MediaType type);

struct ComponentRules {
  // On hold with the address 0.0.0.0 (RFC 3264 8.4): nothing to filter by, so the rules that exist
  // stay as they are and `rules` is empty.
  bool unchanged = false;
  std::vector<MediaRule> rules;  // RTP first; empty if the stream was refused or removed (port 0)
};
// The rules of ims.md 3.3, from the negotiated SDP and the flow descriptions. parse_error: the
// information is malformed, contradictory or not enough for filters that match this call only.
Result<ComponentRules> derive_media_rules(const MediaComponent& media, Ipv4 ue_ip);

}  // namespace gstack::core::pcf
