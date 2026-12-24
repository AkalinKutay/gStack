#pragma once

#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

#include "core/pcf/api.h"

// The measured AARs of ims.md 3.3: caller A 10.46.0.10 port 49152, called party B 10.46.0.11 port
// 50000. Every other input of the tests is one of them with the change that the test names.
namespace gstack::core::pcf::test {

using namespace std::string_literals;

inline constexpr Ipv4 kIpA{0x0A2E000A};
inline constexpr Ipv4 kIpB{0x0A2E000B};
inline constexpr uint16_t kPortA = 49152;
inline constexpr uint16_t kPortB = 50000;

// SDP part of the Codec-Data of the two ends, with its CRLF and the final zero octet
inline const std::string kSdpA =
    "m=audio 49152 RTP/AVP 96\r\nb=AS:42\r\nb=RS:600\r\nb=RR:2000\r\n"
    "a=rtpmap:96 EVS/16000/1\r\n\0"s;
inline const std::string kSdpB =
    "m=audio 50000 RTP/AVP 96\r\nb=AS:41\r\nb=RS:600\r\nb=RR:2000\r\n"
    "a=rtpmap:96 EVS/16000/1\r\n\0"s;

// `sdp` with more lines at its end
std::string with(std::string sdp, std::initializer_list<std::string_view> lines);
// `sdp` with the first `from` replaced; a line disappears with its CRLF and an empty `to`.
std::string replaced(std::string sdp, std::string_view from, std::string_view to);

// permit out 17 from <remote> to <ue>, permit in 17 from <ue> to <remote>, then both for RTCP on
// the next ports
std::vector<FlowDescription> flows(Ipv4 ue, uint16_t ue_port, Ipv4 remote, uint16_t remote_port);

enum class Side : uint8_t { a, b };
struct Sdp {
  std::string offer, answer;
};
// The audio component of one side; the labels are those of a call from A to B, whoever offers.
MediaComponent component(Side side, const Sdp& sdp, uint32_t number = 1);
AfSession af_session(Side side, const Sdp& sdp);
// The call after `holder` has put the other end on hold with c=IN IP4 0.0.0.0 (RFC 3264 8.4)
MediaComponent held_component(Side side, Ipv4 holder, uint32_t number = 1);

// The call as measured: the offer is from A.
inline const Sdp kCall{kSdpA, kSdpB};

}  // namespace gstack::core::pcf::test
