// TS 29.513 V17.14.0 Tables 7.2.3-1 (service information from SDP), 7.2.3-2 (flow descriptions) and
// 7.3.3-1 (authorized QoS), row by row, on the measured call of ims.md 3.3. The expected values are
// derived by hand from the rows, next to each test. "Uplink SDP" is the one that the UE sent.

#include "core/pcf/media_rules.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <ostream>
#include <string>
#include <utility>
#include <vector>

#include "tests/core/pcf/support.h"

namespace gstack::core::pcf::test {
namespace {

struct Gate {
  bool ul = true, dl = true;
  friend bool operator==(const Gate&, const Gate&) = default;
  friend std::ostream& operator<<(std::ostream& out, const Gate& gate) {
    return out << "UL " << (gate.ul ? "open" : "closed") << ", DL "
               << (gate.dl ? "open" : "closed");
  }
};
constexpr Gate kOpen{true, true};
constexpr Gate kClosed{false, false};
constexpr Gate kUlOnly{true, false};
constexpr Gate kDlOnly{false, true};

struct Rate {
  uint64_t ul = 0, dl = 0;
  friend bool operator==(const Rate&, const Rate&) = default;
  friend std::ostream& operator<<(std::ostream& out, const Rate& rate) {
    return out << "UL " << rate.ul << ", DL " << rate.dl;
  }
};

Gate gate(const MediaRule& rule) { return {rule.gate.ul_open, rule.gate.dl_open}; }
Rate rate(const MediaRule& rule) { return {rule.rate.ul, rule.rate.dl}; }

void expect_filters(const MediaRule& rule, Ipv4 remote_ip, uint16_t remote_port, uint16_t ue_port) {
  EXPECT_EQ(rule.ul.remote_ip, remote_ip);
  EXPECT_EQ(rule.ul.protocol, 17);
  EXPECT_EQ(rule.ul.remote_port, remote_port);
  EXPECT_EQ(rule.ul.local_port, 0);
  EXPECT_EQ(rule.dl.remote_ip, remote_ip);
  EXPECT_EQ(rule.dl.protocol, 17);
  EXPECT_EQ(rule.dl.remote_port, 0);
  EXPECT_EQ(rule.dl.local_port, ue_port);
}

std::vector<MediaRule> derived(const MediaComponent& media, Ipv4 ue_ip) {
  Result<ComponentRules> derived = derive_media_rules(media, ue_ip);
  EXPECT_TRUE(derived) << (derived ? "" : derived.error().message);
  EXPECT_FALSE(derived && derived.value().unchanged);
  return derived ? std::move(derived).value().rules : std::vector<MediaRule>{};
}
// RTP and RTCP rule
std::vector<MediaRule> two_rules(Side side, const Sdp& sdp) {
  std::vector<MediaRule> rules = derived(component(side, sdp), side == Side::a ? kIpA : kIpB);
  EXPECT_EQ(rules.size(), 2U);
  rules.resize(2);
  EXPECT_FALSE(rules[0].rtcp);
  EXPECT_TRUE(rules[1].rtcp);
  EXPECT_EQ(gate(rules[1]), kOpen);  // whatever the direction of the media (TS 29.514 4.2.3.3)
  return rules;
}
MediaRule one_rule(Side side, const Sdp& sdp) {
  std::vector<MediaRule> rules = derived(component(side, sdp), side == Side::a ? kIpA : kIpB);
  EXPECT_EQ(rules.size(), 1U);
  rules.resize(1);
  EXPECT_FALSE(rules[0].rtcp);
  return rules[0];
}
bool refused(const MediaComponent& media, Ipv4 ue_ip = kIpA) {
  const Result<ComponentRules> derived = derive_media_rules(media, ue_ip);
  return !derived && derived.error().code == Errc::parse_error;
}
// On hold without an address
bool unchanged(const MediaComponent& media, Ipv4 ue_ip) {
  const Result<ComponentRules> derived = derive_media_rules(media, ue_ip);
  return derived && derived.value().unchanged && derived.value().rules.empty();
}

// ---- The measured call and its variants, results of ims.md 3.3 ----

TEST(PcfMediaRules, MeasuredCall) {
  // A sent b=AS:42 and received b=AS:41. marBwUl comes from the downlink SDP: 41 * 1000; marBwDl
  // from the uplink SDP: 42 * 1000. RTCP: rsBw + rrBw = 600 + 2000 in both directions.
  const auto a = two_rules(Side::a, kCall);
  EXPECT_EQ(rate(a[0]), (Rate{41'000, 42'000}));
  EXPECT_EQ(rate(a[1]), (Rate{2600, 2600}));
  EXPECT_EQ(gate(a[0]), kOpen);
  // Uplink destination: c= and m= of the downlink SDP; downlink destination: m= of the uplink SDP
  expect_filters(a[0], kIpB, 50000, 49152);
  expect_filters(a[1], kIpB, 50001, 49153);

  const auto b = two_rules(Side::b, kCall);
  EXPECT_EQ(rate(b[0]), (Rate{42'000, 41'000}));
  EXPECT_EQ(rate(b[1]), (Rate{2600, 2600}));
  EXPECT_EQ(gate(b[0]), kOpen);
  expect_filters(b[0], kIpA, 49152, 50000);
  expect_filters(b[1], kIpA, 49153, 50001);
}

TEST(PcfMediaRules, HoldByTheCallingParty) {
  const Sdp hold{with(kSdpA, {"a=sendonly"}), with(kSdpB, {"a=recvonly"})};
  // A: answer UE terminated, recvonly -> ENABLED-UPLINK; B: UE originated -> ENABLED-DOWNLINK
  const auto a = two_rules(Side::a, hold);
  EXPECT_EQ(gate(a[0]), kUlOnly);
  EXPECT_EQ(rate(a[0]), (Rate{41'000, 42'000}));
  const auto b = two_rules(Side::b, hold);
  EXPECT_EQ(gate(b[0]), kDlOnly);
  EXPECT_EQ(rate(b[0]), (Rate{42'000, 41'000}));
}

TEST(PcfMediaRules, HoldByTheCalledPartyHasReversedLabels) {
  // The re-INVITE is from B, so the offer has port 50000, but component() labels it like the
  // P-CSCF: "uplink" in the AF session of A.
  const Sdp hold{with(kSdpB, {"a=sendonly"}), with(kSdpA, {"a=recvonly"})};
  ASSERT_TRUE(component(Side::a, hold).codec_data[0].from_ue);
  // A: the answer is UE originated, recvonly -> ENABLED-DOWNLINK; B: UE terminated -> UPLINK
  const auto a = two_rules(Side::a, hold);
  EXPECT_EQ(gate(a[0]), kDlOnly);
  EXPECT_EQ(rate(a[0]), (Rate{41'000, 42'000}));
  expect_filters(a[0], kIpB, 50000, 49152);
  expect_filters(a[1], kIpB, 50001, 49153);
  const auto b = two_rules(Side::b, hold);
  EXPECT_EQ(gate(b[0]), kUlOnly);
  EXPECT_EQ(rate(b[0]), (Rate{42'000, 41'000}));
  expect_filters(b[0], kIpA, 49152, 50000);
}

TEST(PcfMediaRules, InactiveInOfferOrAnswer) {
  for (const Sdp& sdp : {Sdp{with(kSdpA, {"a=inactive"}), with(kSdpB, {"a=inactive"})},
                         Sdp{kSdpA, with(kSdpB, {"a=inactive"})},
                         // NOTE 5: the offer counts for ends that do not understand the attribute.
                         Sdp{with(kSdpA, {"a=inactive"}), kSdpB},
                         Sdp{with(kSdpA, {"a=inactive"}), with(kSdpB, {"a=sendrecv"})}}) {
    for (const Side side : {Side::a, Side::b}) {
      const auto rules = two_rules(side, sdp);
      EXPECT_EQ(gate(rules[0]), kClosed);
      // Both flow descriptions are still supplied, so the rates stay.
      EXPECT_EQ(rate(rules[1]), (Rate{2600, 2600}));
      EXPECT_EQ(rate(rules[0]), side == Side::a ? (Rate{41'000, 42'000}) : (Rate{42'000, 41'000}));
    }
  }
}

// ---- Table 7.2.3-1, Flow Status ----

TEST(PcfMediaRules, FlowStatusFollowsTheAnswer) {
  struct Row {
    const char* direction = nullptr;
    Gate from_ue, to_ue;  // by the direction of the SDP answer
  };
  for (const Row& row : {Row{"a=recvonly", kDlOnly, kUlOnly}, Row{"a=sendonly", kUlOnly, kDlOnly},
                         Row{"a=sendrecv", kOpen, kOpen}, Row{"a=inactive", kClosed, kClosed}}) {
    // NOTE 5: if there is an answer, the direction of the offer is not used.
    for (const std::string& offer : {kSdpA, with(kSdpA, {"a=sendonly"}),
                                     with(kSdpA, {"a=recvonly"}), with(kSdpA, {"a=sendrecv"})}) {
      const Sdp sdp{offer, with(kSdpB, {row.direction})};
      EXPECT_EQ(gate(two_rules(Side::a, sdp)[0]), row.to_ue) << row.direction;
      EXPECT_EQ(gate(two_rules(Side::b, sdp)[0]), row.from_ue) << row.direction;
    }
  }
  for (const char* direction : {"a=sendonly", "a=recvonly"}) {
    EXPECT_EQ(gate(two_rules(Side::a, {with(kSdpA, {direction}), kSdpB})[0]), kOpen);
  }
}

TEST(PcfMediaRules, FlowStatusWithRtcpMuxIsEnabled) {
  // NOTE 12: the RTCP in the flow must pass.
  for (const char* direction : {"a=recvonly", "a=sendonly", "a=sendrecv", "a=inactive"}) {
    const Sdp sdp{with(kSdpA, {"a=rtcp-mux", direction}), with(kSdpB, {"a=rtcp-mux", direction})};
    EXPECT_EQ(gate(one_rule(Side::a, sdp)), kOpen) << direction;
    EXPECT_EQ(gate(one_rule(Side::b, sdp)), kOpen) << direction;
  }
}

TEST(PcfMediaRules, FlowStatusRemoved) {
  const std::string no_a = replaced(kSdpA, "49152", "0");
  const std::string no_b = replaced(kSdpB, "50000", "0");
  EXPECT_TRUE(derived(component(Side::a, {kSdpA, no_b}), kIpA).empty());
  EXPECT_TRUE(derived(component(Side::a, {no_a, no_b}), kIpA).empty());
  EXPECT_TRUE(derived(component(Side::b, {no_a, kSdpB}), kIpB).empty());
}

// ---- Table 7.2.3-1, Max Requested Bandwidth ----

TEST(PcfMediaRules, MaxRequestedBandwidthRows) {
  struct Row {
    const char* b_lines = nullptr;  // in the SDP of B, in place of b=AS:41
    uint64_t rate = 0;
  };
  for (const Row& row :
       {Row{"b=AS:30", 30'000},                                 // b=AS without b=TIAS: * 1000
        Row{"b=TIAS:24400\r\na=maxprate:50", 24'400 + 16'000},  // 320 bit * 50 (NOTE 11)
        Row{"b=AS:99\r\nb=TIAS:24400\r\na=maxprate:50", 40'400},
        Row{"b=AS:41\r\nb=TIAS:24400", 41'000},  // NOTE 11 needs a=maxprate; else as unsupported
        Row{"b=TIAS:24400", 42'000},             // operator specific setting (ims.md 3.3)
        Row{"a=ptime:20", 42'000}}) {
    const Sdp sdp{replaced(kSdpA, "b=AS:42", "b=AS:77"), replaced(kSdpB, "b=AS:41", row.b_lines)};
    EXPECT_EQ(rate(two_rules(Side::a, sdp)[0]), (Rate{row.rate, 77'000})) << row.b_lines;
    EXPECT_EQ(rate(two_rules(Side::b, sdp)[0]), (Rate{77'000, row.rate})) << row.b_lines;
  }
}

TEST(PcfMediaRules, MaxRequestedBandwidthRowsWithRtcpMux) {
  struct Row {
    const char* rtcp_lines = nullptr;  // in both SDPs, in place of b=RS:600 and b=RR:2000
    uint64_t at_41 = 0, at_42 = 0;     // for b=AS:41 and b=AS:42
  };
  for (const Row& row :
       {Row{"b=RS:600\r\nb=RR:2000", 43'600, 44'600},  // + 2600
        Row{"b=RS:600\r\na=x", 41'600, 42'600},        // b=RR or b=RS is present
        Row{"b=RR:2000\r\na=x", 43'000, 44'000}, Row{"b=RS:0\r\nb=RR:0", 41'000, 42'000},
        Row{"a=x\r\na=y", 43'050, 44'100}}) {  // * 1050
    const auto mux = [&](const std::string& sdp) {
      return with(replaced(sdp, "b=RS:600\r\nb=RR:2000", row.rtcp_lines), {"a=rtcp-mux"});
    };
    const Sdp sdp{mux(kSdpA), mux(kSdpB)};
    const MediaRule a = one_rule(Side::a, sdp);
    EXPECT_EQ(rate(a), (Rate{row.at_41, row.at_42})) << row.rtcp_lines;
    expect_filters(a, kIpB, 50000, 49152);
    EXPECT_EQ(rate(one_rule(Side::b, sdp)), (Rate{row.at_42, row.at_41})) << row.rtcp_lines;
  }
  // <Transport-dependent bandwidth> * 1.05 = (24 400 + 16 000) * 1.05 = 42 420; with an odd rate
  // 24 401 + 16 000 = 40 401, * 1.05 = 42 421.05, rounded up
  for (const auto& [tias, expected] :
       {std::pair{"b=TIAS:24400", 42'420U}, std::pair{"b=TIAS:24401", 42'422U}}) {
    const std::string lines = std::string(tias) + "\r\na=maxprate:50\r\na=rtcp-mux";
    const Sdp sdp{replaced(kSdpA, "b=AS:42\r\nb=RS:600\r\nb=RR:2000", lines),
                  replaced(kSdpB, "b=AS:41\r\nb=RS:600\r\nb=RR:2000", lines)};
    EXPECT_EQ(rate(one_rule(Side::a, sdp)), (Rate{expected, expected})) << tias;
  }
}

TEST(PcfMediaRules, RtcpMuxNeedsOfferAndAnswer) {
  // RFC 5761 5.1.1: otherwise RTCP keeps its own port.
  for (const Sdp& sdp :
       {Sdp{with(kSdpA, {"a=rtcp-mux"}), kSdpB}, Sdp{kSdpA, with(kSdpB, {"a=rtcp-mux"})}}) {
    const auto rules = two_rules(Side::a, sdp);
    EXPECT_EQ(rate(rules[0]), (Rate{41'000, 42'000}));
    EXPECT_EQ(rate(rules[1]), (Rate{2600, 2600}));
  }
}

// ---- Table 7.3.3-1 ----

TEST(PcfMediaRules, RtcpRateRows) {
  // Max_DR of RTCP flows. 5 % of marBw: UL of A 0.05 * 41 000 = 2050, DL 0.05 * 42 000 = 2100
  struct Row {
    const char* rtcp_lines = nullptr;
    Rate a;
  };
  for (const Row& row :
       {Row{"b=RS:600\r\nb=RR:2000", {2600, 2600}},  // rsBw + rrBw
        Row{"b=RS:8000\r\nb=RR:6000", {14'000, 14'000}},
        Row{"b=RS:0\r\nb=RR:0", {0, 0}},        // TS 26.114 7.3.1: RTCP is switched off
        Row{"b=RS:0\r\nb=RR:100", {100, 100}},  // both present: no 5 %
        Row{"b=RS:600\r\na=x", {2050, 2100}},   // MAX[0.05 * marBw, rsBw]
        Row{"b=RS:2075\r\na=x", {2075, 2100}}, Row{"b=RS:3000\r\na=x", {3000, 3000}},
        Row{"b=RR:600\r\na=x", {2050, 2100}},  // MAX[0.05 * marBw, rrBw]
        Row{"b=RR:3000\r\na=x", {3000, 3000}}, Row{"a=x\r\na=y", {2050, 2100}}}) {  // 0.05 * marBw
    const auto lines = [&](const std::string& sdp) {
      return replaced(sdp, "b=RS:600\r\nb=RR:2000", row.rtcp_lines);
    };
    const Sdp sdp{lines(kSdpA), lines(kSdpB)};
    const auto rules = two_rules(Side::a, sdp);
    EXPECT_EQ(rate(rules[1]), row.a) << row.rtcp_lines;
    EXPECT_EQ(rate(rules[0]), (Rate{41'000, 42'000})) << row.rtcp_lines;
    EXPECT_EQ(rate(two_rules(Side::b, sdp)[1]), (Rate{row.a.dl, row.a.ul})) << row.rtcp_lines;
  }
}

TEST(PcfMediaRules, RtcpBandwidthIsTheOneOfTheAnswer) {
  const auto lines = [](const std::string& sdp, const char* rtcp_lines) {
    return replaced(sdp, "b=RS:600\r\nb=RR:2000", rtcp_lines);
  };
  const auto rtcp = [](Side side, const Sdp& sdp) { return rate(two_rules(side, sdp)[1]); };
  // NOTE 6; TS 26.114 7.3.1: 800 + 400 = 1200 for both ends
  const Sdp differ{lines(kSdpA, "b=RS:8000\r\nb=RR:6000"), lines(kSdpB, "b=RS:800\r\nb=RR:400")};
  EXPECT_EQ(rtcp(Side::a, differ), (Rate{1200, 1200}));
  EXPECT_EQ(rtcp(Side::b, differ), (Rate{1200, 1200}));
  // Values the answer does not have: from the offer, then from the RS-Bandwidth and RR-Bandwidth
  const std::string offer = lines(kSdpA, "b=RS:8000\r\nb=RR:6000");
  EXPECT_EQ(rtcp(Side::a, {offer, lines(kSdpB, "b=RR:400\r\na=x")}), (Rate{8400, 8400}));
  EXPECT_EQ(rtcp(Side::a, {offer, lines(kSdpB, "b=RS:800\r\na=x")}), (Rate{6800, 6800}));

  MediaComponent media =
      component(Side::a, {lines(kSdpA, "a=x\r\na=y"), lines(kSdpB, "a=x\r\na=y")});
  media.rs_bps = 700;
  media.rr_bps = 2500;
  EXPECT_EQ(rate(derived(media, kIpA).at(1)), (Rate{3200, 3200}));
  media.codec_data = component(Side::a, kCall).codec_data;
  EXPECT_EQ(rate(derived(media, kIpA).at(1)), (Rate{2600, 2600}));
}

TEST(PcfMediaRules, ExampleOfTheDesign) {
  // core-network.md 6.8: b=AS:42, b=RS:8000, b=RR:6000 give 42 000 and 14 000, together 56 000.
  const auto lines = [](const std::string& sdp, const char* as) {
    return replaced(sdp, as, "b=AS:42\r\nb=RS:8000\r\nb=RR:6000");
  };
  const auto rules = two_rules(Side::a, {lines(kSdpA, "b=AS:42\r\nb=RS:600\r\nb=RR:2000"),
                                         lines(kSdpB, "b=AS:41\r\nb=RS:600\r\nb=RR:2000")});
  EXPECT_EQ(rate(rules[0]), (Rate{42'000, 42'000}));
  EXPECT_EQ(rate(rules[1]), (Rate{14'000, 14'000}));
}

TEST(PcfMediaRules, FiveQiRows) {
  EXPECT_EQ(five_qi(MediaType::audio), 1);
  EXPECT_EQ(five_qi(MediaType::video), 2);
  // 5QI 9 for the others is no GBR flow, so there is no rule of this kind for them.
  for (const MediaType type : {MediaType::data, MediaType::application, MediaType::control,
                               MediaType::text, MediaType::message, MediaType::other}) {
    EXPECT_EQ(five_qi(type), std::nullopt);
  }
}

// ---- Table 7.2.3-2, Flow Description ----

TEST(PcfMediaRules, RtcpPortOfTheSdp) {
  // RFC 3605. The flow descriptions of the P-CSCF still have the next ports.
  const Sdp sdp{with(kSdpA, {"a=rtcp:53020"}), with(kSdpB, {"a=rtcp:54000 IN IP4 10.46.0.11"})};
  const auto a = two_rules(Side::a, sdp);
  expect_filters(a[0], kIpB, 50000, 49152);
  expect_filters(a[1], kIpB, 54000, 53020);
  const auto b = two_rules(Side::b, sdp);
  expect_filters(b[1], kIpA, 53020, 54000);
}

TEST(PcfMediaRules, OrderDoesNotMatter) {
  // The offer has no direction; the answer, UE terminated and sendonly, leaves the downlink open.
  MediaComponent media = component(Side::a, {kSdpA, with(kSdpB, {"a=sendonly"})});
  std::reverse(media.codec_data.begin(), media.codec_data.end());
  std::reverse(media.sub_components[0].flows.begin(), media.sub_components[0].flows.end());
  auto rules = derived(media, kIpA);
  EXPECT_EQ(rate(rules.at(0)), (Rate{41'000, 42'000}));
  EXPECT_EQ(gate(rules.at(0)), kDlOnly);
  expect_filters(rules.at(0), kIpB, 50000, 49152);
  expect_filters(rules.at(1), kIpB, 50001, 49153);

  // Separate subcomponents for RTP and RTCP, as the table has them
  const std::vector<FlowDescription> all = flows(kIpA, kPortA, kIpB, kPortB);
  media.sub_components = {{2, {all[2], all[3]}}, {1, {all[0]}}, {3, {all[1]}}};
  rules = derived(media, kIpA);
  expect_filters(rules.at(0), kIpB, 50000, 49152);
}

TEST(PcfMediaRules, SourceAddressMayBeAWildcard) {
  MediaComponent media = component(Side::a, kCall);
  for (FlowDescription& flow : media.sub_components[0].flows) {
    flow.src = {};
    flow.src_port = 0;
  }
  expect_filters(derived(media, kIpA).at(0), kIpB, 50000, 49152);
}

// ---- The owner of an SDP ----

TEST(PcfMediaRules, OwnerWhenAPortIsTheRtcpPortOfTheOtherEnd) {
  // B receives RTP on 49153, where A receives RTCP; the P-CSCF puts the RTCP of B on 49155.
  const Sdp sdp{with(kSdpA, {"a=sendonly"}),
                with(replaced(kSdpB, "50000", "49153"), {"a=recvonly"})};
  MediaComponent a = component(Side::a, sdp);
  a.sub_components = {{1,
                       {{Direction::dl, 17, kIpB, kIpA, 49153, 49152},
                        {Direction::ul, 17, kIpA, kIpB, 49152, 49153},
                        {Direction::dl, 17, kIpB, kIpA, 49155, 49153},
                        {Direction::ul, 17, kIpA, kIpB, 49153, 49155}}}};
  auto rules = derived(a, kIpA);
  EXPECT_EQ(rate(rules.at(0)), (Rate{41'000, 42'000}));
  EXPECT_EQ(gate(rules.at(0)), kUlOnly);
  expect_filters(rules.at(0), kIpB, 49153, 49152);

  MediaComponent b = component(Side::b, sdp);
  b.sub_components = {{1,
                       {{Direction::dl, 17, kIpA, kIpB, 49152, 49153},
                        {Direction::ul, 17, kIpB, kIpA, 49153, 49152},
                        {Direction::dl, 17, kIpA, kIpB, 49153, 49155},
                        {Direction::ul, 17, kIpB, kIpA, 49155, 49153}}}};
  rules = derived(b, kIpB);
  EXPECT_EQ(rate(rules.at(0)), (Rate{42'000, 41'000}));
  EXPECT_EQ(gate(rules.at(0)), kDlOnly);
  expect_filters(rules.at(0), kIpA, 49152, 49153);
}

MediaComponent same_ports(Side side, Sdp sdp) {
  sdp.offer = replaced(sdp.offer, "50000", "49152");
  MediaComponent media = component(side, sdp);
  media.sub_components = {
      {1, side == Side::a ? flows(kIpA, 49152, kIpB, 49152) : flows(kIpB, 49152, kIpA, 49152)}};
  return media;
}

TEST(PcfMediaRules, SamePortAtBothEnds) {
  // ims.md 3.3: the owner is unknown, so both directions get the higher rate, 42 000, and a one-way
  // gate opens both. The offer is from B.
  struct Row {
    const char* offer = nullptr;
    const char* answer = nullptr;
    Gate gate;
  };
  for (const Row& row :
       {Row{"a=sendonly", "a=recvonly", kOpen}, Row{"a=recvonly", "a=sendonly", kOpen},
        Row{"a=x", "a=x", kOpen}, Row{"a=inactive", "a=inactive", kClosed},
        Row{"a=inactive", "a=sendrecv", kClosed}}) {
    for (const Side side : {Side::a, Side::b}) {
      const auto rules =
          derived(same_ports(side, {with(kSdpB, {row.offer}), with(kSdpA, {row.answer})}),
                  side == Side::a ? kIpA : kIpB);
      ASSERT_EQ(rules.size(), 2U);
      EXPECT_EQ(rate(rules[0]), (Rate{42'000, 42'000}));
      EXPECT_EQ(gate(rules[0]), row.gate) << row.offer;
      EXPECT_EQ(rate(rules[1]), (Rate{2600, 2600}));
      EXPECT_EQ(gate(rules[1]), kOpen);
      const Ipv4 remote = side == Side::a ? kIpB : kIpA;
      expect_filters(rules[0], remote, 49152, 49152);
      expect_filters(rules[1], remote, 49153, 49153);
    }
  }
}

TEST(PcfMediaRules, SamePortAtBothEndsWithRtcpMux) {
  const auto rules = derived(
      same_ports(Side::a, {with(kSdpB, {"a=rtcp-mux"}), with(kSdpA, {"a=rtcp-mux"})}), kIpA);
  ASSERT_EQ(rules.size(), 1U);
  EXPECT_EQ(rate(rules[0]), (Rate{44'600, 44'600}));  // 42 000 + 600 + 2000
}

TEST(PcfMediaRules, SamePortAtBothEndsButOtherRtcpPorts) {
  // Whose port 53020 is, cannot be known: RTCP is filtered by address and protocol alone.
  const auto rules = derived(same_ports(Side::a, {with(kSdpB, {"a=rtcp:53020"}), kSdpA}), kIpA);
  ASSERT_EQ(rules.size(), 2U);
  expect_filters(rules[0], kIpB, 49152, 49152);
  expect_filters(rules[1], kIpB, 0, 0);
  // The same port in both is no question.
  const auto equal = derived(
      same_ports(Side::a, {with(kSdpB, {"a=rtcp:53020"}), with(kSdpA, {"a=rtcp:53020"})}), kIpA);
  expect_filters(equal.at(1), kIpB, 53020, 53020);
}

// ---- Information that is wrong or missing ----

TEST(PcfMediaRules, NeedsOfferAndAnswer) {
  MediaComponent media = component(Side::a, kCall);
  media.codec_data.pop_back();
  EXPECT_TRUE(refused(media));  // an offer alone
  media.codec_data.push_back(media.codec_data[0]);
  EXPECT_TRUE(refused(media));  // two offers
  media.codec_data[0].is_answer = media.codec_data[1].is_answer = true;
  EXPECT_TRUE(refused(media));  // two answers
  media.codec_data = component(Side::a, kCall).codec_data;
  media.codec_data.push_back(media.codec_data[1]);
  EXPECT_TRUE(refused(media));
  media.codec_data.clear();
  EXPECT_TRUE(refused(media));
}

TEST(PcfMediaRules, MalformedSdpOnEitherSide) {
  for (const std::string& bad :
       {""s, "\0"s, "m=audio x RTP/AVP 96\r\n"s, with(kSdpA, {"m=audio 49154 RTP/AVP 96"})}) {
    EXPECT_TRUE(refused(component(Side::a, {bad, kSdpB})));
    EXPECT_TRUE(refused(component(Side::a, {kSdpB, bad})));
  }
}

TEST(PcfMediaRules, MalformedLinesGetTheDefaults) {
  // b=AS: 42 000 bit/s (ims.md 3.3); b=RS alone: MAX[0.05 * 42 000, 600] = 2100; the contradictory
  // direction counts as none, which is sendrecv.
  const std::string answer =
      with(replaced(replaced(kSdpB, "b=AS:41", "b=AS:4x"), "b=RR:2000", "b=RR:"),
           {"a=sendonly", "a=inactive"});
  const auto rules = two_rules(Side::a, {replaced(kSdpA, "b=RR:2000", "b=RR:x"), answer});
  EXPECT_EQ(rate(rules[0]), (Rate{42'000, 42'000}));
  EXPECT_EQ(rate(rules[1]), (Rate{2100, 2100}));
  EXPECT_EQ(gate(rules[0]), kOpen);
}

TEST(PcfMediaRules, FlowDescriptionsMustFitTheSdp) {
  const auto changed = [](auto change) {
    MediaComponent media = component(Side::a, kCall);
    for (FlowDescription& flow : media.sub_components[0].flows) {
      change(flow);
    }
    return media;
  };
  const auto dl = [](const FlowDescription& flow) { return flow.direction == Direction::dl; };
  EXPECT_FALSE(refused(changed([](FlowDescription&) {})));

  // Another UE, TCP in one direction, or a direction that is missing
  EXPECT_TRUE(refused(component(Side::a, kCall), kIpB));
  for (const Direction direction : {Direction::ul, Direction::dl}) {
    EXPECT_TRUE(refused(changed([&](FlowDescription& flow) {
      if (flow.direction == direction) {
        flow.protocol = 6;
      }
    })));
  }
  EXPECT_TRUE(refused(changed([](FlowDescription& flow) { flow.direction = Direction::ul; })));
  EXPECT_TRUE(refused(changed([](FlowDescription& flow) { flow.direction = Direction::dl; })));
  // A wildcard for a port would match other traffic as well.
  EXPECT_TRUE(refused(changed([](FlowDescription& flow) { flow.dst_port = 0; })));
  // Sources that contradict the other direction
  EXPECT_TRUE(refused(changed([&](FlowDescription& flow) {
    if (dl(flow)) {
      flow.src = {0x0A2E000C};
    }
  })));
  EXPECT_TRUE(refused(changed([&](FlowDescription& flow) {
    if (!dl(flow)) {
      flow.src = {0x0A2E000C};
    }
  })));

  // Ports that are not those of the SDP
  EXPECT_TRUE(refused(component(Side::a, {replaced(kSdpA, "49152", "49154"), kSdpB})));
  EXPECT_TRUE(refused(component(Side::a, {kSdpA, replaced(kSdpB, "50000", "50002")})));
  EXPECT_TRUE(refused(component(Side::a, {kSdpA, replaced(kSdpB, "50000", "49152")})));

  MediaComponent none = component(Side::a, kCall);
  none.sub_components.clear();
  EXPECT_TRUE(refused(none));
}

TEST(PcfMediaRules, HoldWithTheAddressZero) {
  for (const Ipv4 holder : {kIpA, kIpB}) {
    EXPECT_TRUE(unchanged(held_component(Side::a, holder), kIpA));
    EXPECT_TRUE(unchanged(held_component(Side::b, holder), kIpB));
  }
  // The rest must be right, and a refused stream is refused.
  MediaComponent media = held_component(Side::a, kIpB);
  media.codec_data[1].sdp = "m=audio";
  EXPECT_TRUE(refused(media));
  media.codec_data[1].sdp = replaced(kSdpB, "50000", "0");
  EXPECT_TRUE(derived(media, kIpA).empty());
}

TEST(PcfMediaRules, NoPortLeftForRtcp) {
  const auto media = [](std::initializer_list<std::string_view> lines) {
    MediaComponent out =
        component(Side::a, {with(replaced(kSdpA, "49152", "65535"), lines), with(kSdpB, lines)});
    out.sub_components = {{1,
                           {{Direction::dl, 17, kIpB, kIpA, 50000, 65535},
                            {Direction::ul, 17, kIpA, kIpB, 65535, 50000}}}};
    return out;
  };
  EXPECT_TRUE(refused(media({})));
  EXPECT_EQ(derived(media({"a=rtcp-mux"}), kIpA).size(), 1U);
  EXPECT_EQ(derived(media({"a=rtcp:5001"}), kIpA).size(), 2U);
}

}  // namespace
}  // namespace gstack::core::pcf::test
