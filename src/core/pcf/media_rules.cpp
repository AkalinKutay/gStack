#include "core/pcf/media_rules.h"

#include <algorithm>
#include <utility>

#include "core/pcf/sdp.h"

namespace gstack::core::pcf {
namespace {

constexpr uint8_t kUdp = 17;
// b=AS of EVS at 24.4 kbit/s, for SDP without a usable b= line (ims.md 3.3)
constexpr uint64_t kDefaultRateBps = 42'000;

Error insufficient(const char* what) { return {Errc::parse_error, what}; }

struct Negotiation {
  SdpMedia offer, answer;
};

Result<Negotiation> parse_negotiation(const std::vector<CodecData>& codec_data) {
  // An offer alone installs nothing (TS 29.214 V17.6.0 4.4.1).
  if (codec_data.size() != 2 || codec_data[0].is_answer == codec_data[1].is_answer) {
    return insufficient("Codec-Data: not one SDP offer and one SDP answer");
  }
  const size_t answer_index = codec_data[1].is_answer ? 1 : 0;
  Result<SdpMedia> offer = parse_sdp_media(codec_data[1 - answer_index].sdp);
  if (!offer) {
    return offer.error();
  }
  Result<SdpMedia> answer = parse_sdp_media(codec_data[answer_index].sdp);
  if (!answer) {
    return answer.error();
  }
  return Negotiation{offer.value(), answer.value()};
}

template <class Match>
const FlowDescription* find_flow(const MediaComponent& media, Match match) {
  for (const MediaSubComponent& sub : media.sub_components) {
    const auto it = std::find_if(sub.flows.begin(), sub.flows.end(), match);
    if (it != sub.flows.end()) {
      return &*it;
    }
  }
  return nullptr;
}

// Address of the other end if there is a flow to `remote_port` there and one back to `ue_port` of
// the UE. Source addresses may be wildcards (TS 29.513 V17.14.0 Table 7.2.3-2).
std::optional<Ipv4> find_remote(const MediaComponent& media, Ipv4 ue_ip, uint16_t ue_port,
                                uint16_t remote_port) {
  const auto comes_from = [](const FlowDescription& flow, Ipv4 address) {
    return flow.src == address || flow.src == Ipv4{};
  };
  const FlowDescription* ul = find_flow(media, [&](const FlowDescription& flow) {
    return flow.direction == Direction::ul && flow.protocol == kUdp &&
           flow.dst_port == remote_port && comes_from(flow, ue_ip);
  });
  if (ul == nullptr) {
    return std::nullopt;
  }
  const FlowDescription* dl = find_flow(media, [&](const FlowDescription& flow) {
    return flow.direction == Direction::dl && flow.protocol == kUdp && flow.dst_port == ue_port &&
           flow.dst == ue_ip && comes_from(flow, ul->dst);
  });
  return dl != nullptr ? std::optional(ul->dst) : std::nullopt;
}

// Rounded up
constexpr uint64_t five_percent(uint64_t rate) { return (rate + 19) / 20; }

struct RtcpBandwidth {
  std::optional<uint32_t> rs, rr;

  bool given() const { return rs || rr; }
  uint64_t sum() const { return uint64_t{rs.value_or(0)} + rr.value_or(0); }
  // TS 29.513 V17.14.0 Table 7.3.3-1, RTCP IP flow(s)
  uint64_t separate(uint64_t media_rate) const {
    return rs && rr ? sum() : std::max(five_percent(media_rate), sum());
  }
  // The same, Table 7.2.3-1: what a multiplexed flow needs in addition
  uint64_t multiplexed(uint64_t media_rate) const {
    return given() ? sum() : five_percent(media_rate);
  }
};

std::optional<uint32_t> first_of(std::optional<uint32_t> a, std::optional<uint32_t> b,
                                 std::optional<uint32_t> c) {
  return a ? a : b ? b : c;
}

GateStatus rtp_gate(const Negotiation& sdp, bool owner_known, bool answer_from_ue) {
  if (sdp.offer.direction == SdpDirection::inactive ||
      sdp.answer.direction == SdpDirection::inactive) {
    return {false, false};
  }
  const SdpDirection direction = sdp.answer.direction.value_or(SdpDirection::sendrecv);
  if (direction == SdpDirection::sendrecv || !owner_known) {
    return {};
  }
  const bool ul_only = (direction == SdpDirection::sendonly) == answer_from_ue;
  return {ul_only, !ul_only};
}

SdfFilter ul_filter(Ipv4 remote, uint16_t port) { return {remote, kUdp, port, 0}; }
SdfFilter dl_filter(Ipv4 remote, uint16_t port) { return {remote, kUdp, 0, port}; }

}  // namespace

std::optional<uint8_t> five_qi(MediaType type) {
  switch (type) {
    case MediaType::audio:
      return uint8_t{1};
    case MediaType::video:
      return uint8_t{2};
    default:
      return std::nullopt;
  }
}

Result<ComponentRules> derive_media_rules(const MediaComponent& media, Ipv4 ue_ip) {
  const Result<Negotiation> parsed = parse_negotiation(media.codec_data);
  if (!parsed) {
    return parsed.error();
  }
  const Negotiation& sdp = parsed.value();
  if (sdp.offer.port == 0 || sdp.answer.port == 0) {
    return ComponentRules{};
  }
  if (find_flow(media, [](const FlowDescription& flow) { return flow.dst == Ipv4{}; }) != nullptr) {
    return ComponentRules{true, {}};
  }

  // The label of the P-CSCF is wrong after a re-INVITE of the called party, the ports are not. If
  // both ends use the same port, both assignments fit.
  const std::optional<Ipv4> if_offer_from_ue =
      find_remote(media, ue_ip, sdp.offer.port, sdp.answer.port);
  const std::optional<Ipv4> if_answer_from_ue =
      find_remote(media, ue_ip, sdp.answer.port, sdp.offer.port);
  if (!if_offer_from_ue && !if_answer_from_ue) {
    return insufficient("Flow-Description: no RTP flow between the ports of the SDP");
  }
  const bool owner_known = !if_offer_from_ue || !if_answer_from_ue;
  const bool answer_from_ue = !if_offer_from_ue;
  const Ipv4 remote_ip = if_offer_from_ue ? *if_offer_from_ue : *if_answer_from_ue;
  const SdpMedia& ue = answer_from_ue ? sdp.answer : sdp.offer;
  const SdpMedia& remote = answer_from_ue ? sdp.offer : sdp.answer;

  // An SDP limits what its sender receives. Without an owner nobody may get too little.
  BitRates rtp{ue.rate_bps.value_or(kDefaultRateBps), remote.rate_bps.value_or(kDefaultRateBps)};
  if (!owner_known) {
    rtp.dl = rtp.ul = std::max(rtp.dl, rtp.ul);
  }
  // The values of the answer are the negotiated ones (TS 26.114 V17.9.0 7.3.1).
  const RtcpBandwidth rtcp{first_of(sdp.answer.rs_bps, sdp.offer.rs_bps, media.rs_bps),
                           first_of(sdp.answer.rr_bps, sdp.offer.rr_bps, media.rr_bps)};

  std::vector<MediaRule> rules(1);
  rules[0] = {false, rtp, rtp_gate(sdp, owner_known, answer_from_ue),
              ul_filter(remote_ip, remote.port), dl_filter(remote_ip, ue.port)};
  if (sdp.offer.rtcp_mux && sdp.answer.rtcp_mux) {  // RFC 5761 5.1.1
    rules[0].rate = {rtp.dl + rtcp.multiplexed(rtp.dl), rtp.ul + rtcp.multiplexed(rtp.ul)};
    rules[0].gate = {};
    return ComponentRules{false, std::move(rules)};
  }

  if (ue.rtcp_port == 0 || remote.rtcp_port == 0) {
    return insufficient("SDP: no port left for RTCP");
  }
  SdfFilter ul = ul_filter(remote_ip, remote.rtcp_port);
  SdfFilter dl = dl_filter(remote_ip, ue.rtcp_port);
  if (!owner_known && ue.rtcp_port != remote.rtcp_port) {
    // Either port may be the one of the UE: only the addresses are left to filter by.
    ul.remote_port = 0;
    dl.local_port = 0;
  }
  rules.push_back({true, {rtcp.separate(rtp.dl), rtcp.separate(rtp.ul)}, {}, ul, dl});
  return ComponentRules{false, std::move(rules)};
}

}  // namespace gstack::core::pcf
