#include "tests/core/pcf/support.h"

namespace gstack::core::pcf::test {

std::string with(std::string sdp, std::initializer_list<std::string_view> lines) {
  if (sdp.ends_with('\0')) {
    sdp.pop_back();
  }
  for (const std::string_view line : lines) {
    sdp.append(line).append("\r\n");
  }
  sdp.push_back('\0');
  return sdp;
}

std::string replaced(std::string sdp, std::string_view from, std::string_view to) {
  const size_t at = sdp.find(from);
  GSTACK_ASSERT(at != std::string::npos && "the text to replace is not there");
  return sdp.replace(at, from.size(), to);
}

std::vector<FlowDescription> flows(Ipv4 ue, uint16_t ue_port, Ipv4 remote, uint16_t remote_port) {
  std::vector<FlowDescription> out;
  for (const uint16_t offset : {uint16_t{0}, uint16_t{1}}) {
    const auto at_ue = static_cast<uint16_t>(ue_port + offset);
    const auto at_remote = static_cast<uint16_t>(remote_port + offset);
    out.push_back({Direction::dl, 17, remote, ue, at_remote, at_ue});
    out.push_back({Direction::ul, 17, ue, remote, at_ue, at_remote});
  }
  return out;
}

MediaComponent component(Side side, const Sdp& sdp, uint32_t number) {
  const bool a = side == Side::a;
  MediaComponent out;
  out.number = number;
  out.type = MediaType::audio;
  out.codec_data = {{a, false, sdp.offer}, {!a, true, sdp.answer}};
  out.sub_components = {
      {1, a ? flows(kIpA, kPortA, kIpB, kPortB) : flows(kIpB, kPortB, kIpA, kPortA)}};
  return out;
}

MediaComponent held_component(Side side, Ipv4 holder, uint32_t number) {
  MediaComponent out = component(side, kCall, number);
  for (FlowDescription& flow : out.sub_components[0].flows) {
    (flow.dst == holder ? flow.dst : flow.src) = {};
  }
  return out;
}

AfSession af_session(Side side, const Sdp& sdp) {
  return {side == Side::a ? kIpA : kIpB, "", {component(side, sdp)}};
}

}  // namespace gstack::core::pcf::test
