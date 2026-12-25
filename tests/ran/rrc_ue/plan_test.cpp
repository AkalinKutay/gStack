#include <gtest/gtest.h>

#include <array>
#include <map>
#include <set>
#include <stdexcept>
#include <utility>
#include <vector>

#include "ran/rrc/ue/bearers.h"
#include "ran/rrc/ue/l2_config.h"
#include "tests/ran/rrc_codec/support.h"
#include "tests/ran/rrc_ue/network.h"

// Which DRB carries which flow, and what RLC, PDCP and SDAP do with it: ran-protocols.md 3.6, 5,
// 6.7, 6.8. The expected values are those of the tables there.
namespace gstack::ran::rrc::test {
namespace {

constexpr auto kResources = RadioNetworkCause::RadioResourcesNotAvailable;

class Plan : public testing::Test {
 protected:
  Plan() : cell_(make_test_cell(20)) {
    rules_.capabilities.um_short_sn = rules_.capabilities.um_long_sn = true;
  }

  BearerPlan plan() const { return {held_, used_ids_, rules_}; }
  // Takes over what a plan has made.
  void adopt(const BearerPlan& plan) {
    held_ = plan.bearers();
    used_ids_ = plan.used_ids();
  }
  std::vector<SessionResult> set_up(const std::vector<SessionSetup>& sessions) {
    BearerPlan made = plan();
    std::vector<SessionResult> results = made.set_up(sessions);
    adopt(made);
    return results;
  }
  SessionResult set_up(PduSessionId id, std::vector<QosFlowSetup> flows) {
    return set_up({Network::session(id, std::move(flows))}).at(0);
  }
  SessionResult modify(const SessionModify& request) {
    BearerPlan made = plan();
    SessionResult result = made.modify({request}).at(0);
    adopt(made);
    return result;
  }
  const Drb& drb_of(PduSessionId session, Qfi qfi) const {
    const Drb* const drb = held_.find_flow(session, qfi);
    if (drb == nullptr) throw std::runtime_error("the flow has no DRB");
    return *drb;
  }
  static RadioNetworkCause cause(const NgapCause& of) {
    EXPECT_EQ(of.group, NgapCause::Group::RadioNetwork);
    return static_cast<RadioNetworkCause>(of.value);
  }
  static std::map<Qfi, RadioNetworkCause> failed(const SessionResult& result) {
    std::map<Qfi, RadioNetworkCause> causes;
    for (const QosFlowCause& flow : result.failed) causes[flow.qfi] = cause(flow.cause);
    return causes;
  }

  CellConfig cell_;
  Bearers held_;
  uint32_t used_ids_ = 0;
  uint32_t next_teid_ = 100;
  bool admits_ = true;
  BearerRules rules_{
      .cell = cell_,
      .n3_address = {.bytes = {127, 0, 0, 2}, .len = 4},
      .capabilities = {},
      .security = {NeaId::Nea2, NiaId::Nia2},
      .header_compression = false,
      .new_teid = [this](PduSessionId) { return next_teid_++; },
      .admit = [this](const Bearers&, PduSessionId, const QosFlowSetup&) { return admits_; }};
};

TEST_F(Plan, DataSessionGetsTheDefaultDrb) {
  const SessionResult result = set_up(5, {Network::flow(9, 9)});
  EXPECT_TRUE(result.ok);
  EXPECT_EQ(result.flows, std::vector<Qfi>{9});
  EXPECT_EQ(result.dl.teid, 100U);
  EXPECT_EQ(result.dl.peer.bytes[3], 2);
  EXPECT_FALSE(result.security_reported);
  const Drb& drb = drb_of(5, 9);
  EXPECT_EQ(drb.config.id, 1);
  EXPECT_TRUE(drb.config.sdap.default_drb && drb.config.sdap.ul_header);
  EXPECT_FALSE(drb.config.sdap.dl_header);
  // 3.6, 4.1, 4.2, 4.3
  EXPECT_EQ(drb.rlc.mode, RlcConfig::Mode::Am);
  EXPECT_EQ(drb.rlc.sn_bits, 18);
  EXPECT_EQ(drb.rlc.max_retx_threshold, 32);
  EXPECT_EQ(drb.config.pdcp.sn_bits, 18);
  EXPECT_EQ(drb.config.pdcp.discard_ms, 150);
  EXPECT_EQ(drb.config.pdcp.t_reordering_ms, 80);
  EXPECT_TRUE(drb.config.pdcp.status_report_required);
  // 6.7 without a policy
  EXPECT_TRUE(drb.config.cipher);
  EXPECT_FALSE(drb.config.integrity);
  const LogicalChannelConfig channel = channel_of(drb);
  EXPECT_EQ(channel.lcid, 4);
  EXPECT_EQ(channel.lcg, 4);
  EXPECT_GE(channel.priority, 8);
  EXPECT_EQ(channel.pbr_kbyte_s, 8U);
}

// 6.8.1, 6.8.2: the IMS session with a voice and a video call
TEST_F(Plan, CallsGetDrbsOfTheirOwn) {
  rules_.header_compression = true;
  rules_.capabilities.rohc_rtp = rules_.capabilities.rohc_udp = true;
  rules_.capabilities.rohc_max_contexts = 16;
  set_up(6, {Network::flow(1, 5)});
  QosFlowSetup video = Network::flow(3, 2);
  video.qos.gfbr_dl = video.qos.gfbr_ul = 384'000;
  SessionModify call{};
  call.id = 6;
  call.add_or_modify = {Network::voice(2), video};
  const SessionResult result = modify(call);
  EXPECT_TRUE(result.ok);
  EXPECT_EQ(result.flows, (std::vector<Qfi>{2, 3}));

  const Drb& signalling = drb_of(6, 1);
  EXPECT_EQ(signalling.config.pdcp.discard_ms, kInf16);
  EXPECT_EQ(channel_of(signalling).priority, 4);
  EXPECT_EQ(channel_of(signalling).lcg, 1);

  const Drb& voice = drb_of(6, 2);
  EXPECT_EQ(voice.rlc.mode, RlcConfig::Mode::Um);
  EXPECT_EQ(voice.rlc.sn_bits, 6);
  EXPECT_EQ(voice.rlc.t_reassembly_ms, 35);
  EXPECT_EQ(voice.rlc.discard_ms, 75);
  EXPECT_EQ(voice.config.pdcp.sn_bits, 12);
  EXPECT_EQ(voice.config.pdcp.discard_ms, 75);
  EXPECT_EQ(voice.config.pdcp.t_reordering_ms, 40);
  EXPECT_EQ(voice.config.pdcp.rohc_max_cid, 15);
  EXPECT_TRUE(voice.config.pdcp.rohc_rtp && voice.config.pdcp.rohc_udp);
  EXPECT_FALSE(voice.config.sdap.ul_header || voice.config.sdap.default_drb);
  EXPECT_EQ(channel_of(voice).priority, 5);
  EXPECT_EQ(channel_of(voice).lcg, 2);
  EXPECT_EQ(channel_of(voice).pbr_kbyte_s, 8U);  // 40 kbit/s = 5 kByte/s

  const Drb& moving = drb_of(6, 3);
  EXPECT_EQ(moving.rlc.sn_bits, 12);
  EXPECT_EQ(moving.config.pdcp.discard_ms, 100);
  EXPECT_EQ(moving.config.pdcp.rohc_max_cid, 0);
  EXPECT_EQ(channel_of(moving).priority, 6);
  EXPECT_EQ(channel_of(moving).lcg, 3);
  EXPECT_EQ(channel_of(moving).pbr_kbyte_s, 64U);  // 384 kbit/s = 48 kByte/s
}

TEST_F(Plan, RohcNeedsBothEnds) {
  set_up(6, {Network::flow(1, 5), Network::voice(2)});
  EXPECT_EQ(drb_of(6, 2).config.pdcp.rohc_max_cid, 0);
  rules_.header_compression = true;
  set_up(7, {Network::flow(1, 5), Network::voice(2)});
  EXPECT_EQ(drb_of(7, 2).config.pdcp.rohc_max_cid, 0) << "a UE without profile 0x0001";
  rules_.capabilities.rohc_rtp = true;
  rules_.capabilities.rohc_max_contexts = 4;
  set_up(8, {Network::flow(1, 5), Network::voice(2)});
  EXPECT_EQ(drb_of(8, 2).config.pdcp.rohc_max_cid, 4);
}

// 5: one DRB for each priority level, 5QI 5 apart from the others
TEST_F(Plan, FlowsOfOnePriorityShareADrb) {
  const SessionResult result =
      set_up(5, {Network::flow(1, 6), Network::flow(2, 9), Network::flow(3, 6), Network::flow(4, 5),
                 Network::flow(5, 9)});
  EXPECT_TRUE(result.ok);
  EXPECT_EQ(result.flows.size(), 5U);
  EXPECT_EQ(held_.drbs.size(), 3U);
  EXPECT_EQ(drb_of(5, 1).config.id, drb_of(5, 3).config.id);
  EXPECT_EQ(drb_of(5, 2).config.id, drb_of(5, 5).config.id);
  EXPECT_TRUE(drb_of(5, 1).config.sdap.default_drb);
  EXPECT_TRUE(drb_of(5, 2).config.sdap.ul_header) << "two flows need the header";
  EXPECT_FALSE(drb_of(5, 4).config.sdap.ul_header) << "one flow does not";

  // A flow that comes later joins only a DRB with the header.
  SessionModify more{};
  more.id = 5;
  more.add_or_modify = {Network::flow(6, 6), Network::flow(7, 5)};
  EXPECT_TRUE(modify(more).ok);
  EXPECT_EQ(drb_of(5, 6).config.id, drb_of(5, 1).config.id);
  EXPECT_NE(drb_of(5, 7).config.id, drb_of(5, 4).config.id);
}

// TS 38.413 8.2.1.4
TEST_F(Plan, WrongSessionsFail) {
  EXPECT_TRUE(set_up(5, {Network::flow(9, 9)}).ok);
  SessionSetup foreign = Network::session(9, {Network::flow(9, 9)});
  foreign.snssai = {.sst = 1, .has_sd = true, .sd = 7};
  const auto results = set_up({Network::session(5, {Network::flow(9, 9)}),
                               Network::session(6, {Network::flow(9, 9)}),
                               Network::session(7, {Network::flow(9, 9)}),
                               Network::session(7, {Network::flow(8, 9)}), foreign});
  EXPECT_EQ(cause(results[0].cause), RadioNetworkCause::MultiplePduSessionIdInstances);
  EXPECT_TRUE(results[1].ok);
  EXPECT_EQ(cause(results[2].cause), RadioNetworkCause::MultiplePduSessionIdInstances);
  EXPECT_EQ(cause(results[3].cause), RadioNetworkCause::MultiplePduSessionIdInstances);
  EXPECT_EQ(cause(results[4].cause), RadioNetworkCause::SliceNotSupported);
  EXPECT_EQ(held_.session_ids(), (std::vector<PduSessionId>{5, 6}));
}

TEST_F(Plan, WrongFlowsFailAlone) {
  QosFlowSetup fast = Network::flow(4, 82);  // 9 ms: shorter than HARQ takes
  fast.qos.gfbr_dl = 1000;
  const SessionResult result =
      set_up(5, {Network::flow(9, 9), Network::flow(2, 6), Network::flow(2, 7), fast});
  EXPECT_TRUE(result.ok);
  EXPECT_EQ(result.flows, std::vector<Qfi>{9});
  EXPECT_EQ(result.failed.size(), 3U);
  EXPECT_EQ(failed(result),
            (std::map<Qfi, RadioNetworkCause>{{2, RadioNetworkCause::MultipleQosFlowIdInstances},
                                              {4, RadioNetworkCause::NotSupported5qi}}));
  admits_ = false;
  const SessionResult refused = set_up(6, {Network::voice(1)});
  EXPECT_FALSE(refused.ok);
  EXPECT_EQ(cause(refused.cause), kResources);
  EXPECT_EQ(held_.find_session(6), nullptr);
}

TEST_F(Plan, SixteenDrbsAreTheLimit) {
  std::vector<QosFlowSetup> flows{Network::flow(63, 9)};
  for (Qfi qfi = 1; qfi <= 20; ++qfi) flows.push_back(Network::voice(qfi));
  const SessionResult result = set_up(5, flows);
  EXPECT_EQ(result.flows.size(), 16U);
  EXPECT_EQ(result.failed.size(), 5U);
  EXPECT_EQ(cause(result.failed[0].cause), kResources);
  EXPECT_FALSE(plan().out_of_ids());
}

// 6.7
TEST_F(Plan, UserPlaneFollowsTheSecurityPolicy) {
  struct Case {
    UpPolicy integrity, confidentiality;
    uint32_t limit;
    bool integrity_on, cipher_on, reported;
  };
  using enum UpPolicy;
  PduSessionId id = 1;
  const auto result_of = [&](const Case& tested) {
    SessionSetup session = Network::session(id++, {Network::flow(9, 9)});
    session.security = SecurityPolicy{tested.integrity, tested.confidentiality, tested.limit, 0};
    return set_up({session}).at(0);
  };
  for (const Case& tested : {Case{NotNeeded, Required, 0, false, true, false},
                             Case{Required, Required, 64, true, true, false},
                             Case{Required, NotNeeded, 0, true, false, false},
                             Case{Preferred, Preferred, 0, true, true, true},
                             Case{Preferred, Required, 64, false, true, true},
                             Case{NotNeeded, NotNeeded, 0, false, false, false}}) {
    const SessionResult result = result_of(tested);
    EXPECT_TRUE(result.ok);
    EXPECT_EQ(result.integrity_on, tested.integrity_on) << int{result.id};
    EXPECT_EQ(result.confidentiality_on, tested.cipher_on) << int{result.id};
    EXPECT_EQ(result.security_reported, tested.reported) << int{result.id};
    EXPECT_EQ(held_.drbs.back().config.integrity, tested.integrity_on);
    EXPECT_EQ(held_.drbs.back().config.cipher, tested.cipher_on);
  }
  // A null algorithm keeps no promise.
  rules_.security = {NeaId::Nea0, NiaId::Nia0};
  EXPECT_EQ(cause(result_of({Required, NotNeeded, 0, false, false, false}).cause),
            RadioNetworkCause::UpIntegrityNotPossible);
  EXPECT_EQ(cause(result_of({NotNeeded, Required, 0, false, false, false}).cause),
            RadioNetworkCause::UpConfidentialityNotPossible);
  const SessionResult weak = result_of({Preferred, Preferred, 0, false, false, true});
  EXPECT_TRUE(weak.ok && weak.security_reported);
  EXPECT_FALSE(weak.integrity_on || weak.confidentiality_on);
}

TEST_F(Plan, SlowIntegrityProtectionTakesNoFastFlow) {
  SessionSetup session = Network::session(
      5, {Network::flow(9, 9), Network::voice(1, 40'000), Network::voice(2, 80'000)});
  session.security = SecurityPolicy{UpPolicy::Required, UpPolicy::Required, 64, 64};
  const SessionResult result = set_up({session}).at(0);
  EXPECT_EQ(result.flows, (std::vector<Qfi>{9, 1}));
  EXPECT_EQ(failed(result), (std::map<Qfi, RadioNetworkCause>{{2, kResources}}));
}

// 6.8.3: a flow stays on its DRB.
TEST_F(Plan, AModificationThatNeedsAnotherDrbFails) {
  set_up(6, {Network::flow(1, 5), Network::flow(8, 9), Network::flow(9, 9), Network::voice(2)});
  const Bearers before = held_;
  const auto change = [&](const QosFlowSetup& flow) {
    SessionModify request{};
    request.id = 6;
    request.add_or_modify = {flow};
    BearerPlan made = plan();
    return made.modify({request}).at(0);
  };
  using enum RadioNetworkCause;
  const auto expect_refused = [&](const QosFlowSetup& flow) {
    const SessionResult result = change(flow);
    EXPECT_FALSE(result.ok);
    EXPECT_EQ(cause(result.cause), NotSupported5qi) << int{flow.qfi};
  };
  expect_refused(Network::flow(2, 9));  // GBR to non-GBR
  expect_refused(Network::voice(1));    // and back
  QosFlowSetup streaming = Network::flow(2, 4);
  streaming.qos.gfbr_dl = 1000;
  expect_refused(streaming);  // RLC UM to AM
  QosFlowSetup video = Network::flow(2, 2);
  video.qos.gfbr_dl = 1000;
  expect_refused(video);                // RLC SN of 6 to 12 bits
  expect_refused(Network::flow(8, 6));  // away from the priority of the other flow on the DRB
  EXPECT_TRUE(change(Network::flow(1, 6)).ok) << "alone on its DRB, a flow takes it along";

  SessionModify faster{};
  faster.id = 6;
  faster.add_or_modify = {Network::voice(2, 100'000)};
  EXPECT_TRUE(modify(faster).ok);
  EXPECT_EQ(drb_of(6, 2).config.id, before.find_flow(6, 2)->config.id);
  EXPECT_EQ(channel_of(drb_of(6, 2)).pbr_kbyte_s, 16U);  // 100 kbit/s = 12.5 kByte/s
}

// TS 38.413 8.2.3.2, 8.2.3.4
TEST_F(Plan, ModifiesAndReleasesFlows) {
  set_up(6, {Network::flow(1, 5), Network::voice(2), Network::voice(3)});
  const DrbId old = drb_of(6, 2).config.id;
  const NgapCause any{NgapCause::Group::Nas, 0};
  SessionModify request{};
  request.id = 6;
  request.release = {{2, any}, {3, any}, {40, any}};
  request.add_or_modify = {Network::voice(3), Network::voice(4), Network::voice(5),
                           Network::voice(5)};
  request.ambr = Ambr{7, 8};
  const SessionResult result = modify(request);
  EXPECT_TRUE(result.ok);
  EXPECT_EQ(result.flows, std::vector<Qfi>{4});
  using enum RadioNetworkCause;
  EXPECT_EQ(failed(result), (std::map<Qfi, RadioNetworkCause>{{3, MultipleQosFlowIdInstances},
                                                              {5, MultipleQosFlowIdInstances}}));
  EXPECT_EQ(held_.find_flow(6, 2), nullptr);
  EXPECT_NE(held_.find_flow(6, 3), nullptr) << "the flow is not released";
  EXPECT_EQ(held_.find_drb(old), nullptr);
  EXPECT_NE(drb_of(6, 4).config.id, old) << "6.8.6: no identity twice under one key";
  EXPECT_EQ(held_.sessions[0].ambr->ul, 8U);

  SessionModify unknown{};
  unknown.id = 44;
  EXPECT_EQ(cause(modify(unknown).cause), UnknownPduSessionId);
  BearerPlan twice = plan();
  for (const SessionResult& same : twice.modify({request, request})) {
    EXPECT_EQ(cause(same.cause), MultiplePduSessionIdInstances);
  }
}

// 6.8.3: neither the default DRB nor the last one goes without its session.
TEST_F(Plan, TheDefaultDrbOutlivesItsFlows) {
  set_up(5, {Network::flow(9, 9)});
  const NgapCause any{NgapCause::Group::Nas, 0};
  SessionModify request{};
  request.id = 5;
  request.release = {{9, any}};
  EXPECT_TRUE(modify(request).ok);
  EXPECT_EQ(held_.find_flow(5, 9), nullptr);
  ASSERT_EQ(held_.drbs.size(), 1U);
  EXPECT_EQ(held_.drbs[0].config.sdap.qfi_mask, uint64_t{1} << 9) << "SDAP needs a flow";
  request.release.clear();
  request.add_or_modify = {Network::flow(8, 9)};
  EXPECT_TRUE(modify(request).ok);
  EXPECT_EQ(held_.drbs.size(), 1U);
  EXPECT_EQ(held_.drbs[0].config.sdap.qfi_mask, uint64_t{1} << 8);
}

// 6.8.6
TEST_F(Plan, IdentitiesRunOut) {
  set_up(6, {Network::flow(1, 5)});
  std::set<DrbId> seen{1};
  const NgapCause any{NgapCause::Group::Nas, 0};
  for (int call = 0; call < 28; ++call) {
    SessionModify request{};
    request.id = 6;
    request.add_or_modify = {Network::voice(2)};
    ASSERT_TRUE(modify(request).ok) << call;
    EXPECT_TRUE(seen.insert(drb_of(6, 2).config.id).second);
    request.add_or_modify.clear();
    request.release = {{2, any}};
    modify(request);
  }
  EXPECT_EQ(seen.size(), 29U);
  EXPECT_EQ(*seen.rbegin(), 29);
  SessionModify request{};
  request.id = 6;
  request.add_or_modify = {Network::voice(2)};
  BearerPlan last = plan();
  EXPECT_FALSE(last.modify({request}).at(0).ok);
  EXPECT_TRUE(last.out_of_ids());
  EXPECT_FALSE(last.replace(1));
}

TEST_F(Plan, AReplacementKeepsAllButTheIdentity) {
  set_up(5, {Network::flow(8, 9), Network::flow(9, 9)});
  BearerPlan made = plan();
  EXPECT_FALSE(made.replace(7));
  ASSERT_TRUE(made.replace(1));
  ASSERT_EQ(made.bearers().drbs.size(), 1U);
  const Drb& drb = made.bearers().drbs[0];
  EXPECT_EQ(drb.config.id, 2);
  EXPECT_EQ(drb.config.sdap.qfi_mask, held_.drbs[0].config.sdap.qfi_mask);
  EXPECT_TRUE(drb.config.sdap.default_drb);
}

// --- The configuration of L2 ------------------------------------------------------------------

// ran-protocols.md 2.13: no two UEs share a resource for SR, CSI or SRS.
TEST(SetupConfig, ResourcesOfTheUesAreDisjoint) {
  for (const uint16_t bandwidth : kBandwidthsMhz) {
    const CellConfig cell = make_test_cell(bandwidth);
    const uint16_t last = static_cast<uint16_t>(cell.phy.carrier_n_rb - 1);
    std::set<std::array<unsigned, 4>> sr, csi, srs;
    for (uint8_t u = 0; u <= kMaxPucchIndex; ++u) {
      const UeL2Config config = make_setup_config(cell, u, 1);
      const PucchConfig& pucch = config.pucch;
      ASSERT_EQ(pucch.resources.size(), 6U);
      const unsigned group = u % 6U, q = u / 6U;
      EXPECT_EQ(pucch.resources[0].start_symbol, 2 * group);
      EXPECT_EQ(pucch.resources[0].initial_cyclic_shift, 4 * (q / 2));
      EXPECT_EQ(pucch.resources[4].second_hop_rb, last - 3);
      EXPECT_EQ(config.sr.offset_slots, 8 + q % 2);
      const std::array<uint16_t, 6> offsets{8, 9, 18, 19, 28, 29};
      EXPECT_EQ(config.csi.offset_slots, offsets[q]);
      EXPECT_TRUE(sr.insert({pucch.resources[0].start_rb, pucch.resources[0].start_symbol,
                             pucch.resources[0].initial_cyclic_shift, config.sr.offset_slots})
                      .second);
      EXPECT_TRUE(csi.insert({pucch.resources[4].start_rb, pucch.resources[4].start_symbol, 0U,
                              config.csi.offset_slots})
                      .second);
      EXPECT_EQ(config.srs.offset_slots % 10, 7) << "the special slot";
      EXPECT_TRUE(
          srs.insert({config.srs.comb_offset, config.srs.cyclic_shift, 0U, config.srs.offset_slots})
              .second);
    }
  }
}

TEST(L2Config, HasTheLimitsOfTheSessions) {
  const CellConfig cell = make_test_cell(20);
  const UeL2Config setup = make_setup_config(cell, 0, 1);
  EXPECT_EQ(setup.pdsch.mcs_table, McsTable::Qam64);
  UeCapabilities capabilities{};
  capabilities.pdsch_256qam = true;
  Bearers bearers;
  bearers.sessions.push_back({.id = 1,
                              .ul = {},
                              .dl_teid = 1,
                              .ambr = Ambr{100, 20},
                              .cipher = true,
                              .integrity = true,
                              .max_integrity_kbps_ul = 64,
                              .max_integrity_kbps_dl = 0});
  bearers.sessions.push_back({.id = 2,
                              .ul = {},
                              .dl_teid = 2,
                              .ambr = Ambr{50, 10},
                              .cipher = true,
                              .integrity = false,
                              .max_integrity_kbps_ul = 1,
                              .max_integrity_kbps_dl = 0});
  // 2.4.1: min(sum of the Session-AMBRs, UE-AMBR)
  UeL2Config config = make_config(setup, capabilities, bearers, 2, Ambr{120, 1000});
  EXPECT_EQ(config.sched.ambr_dl, 120U);
  EXPECT_EQ(config.sched.ambr_ul, 30U);
  EXPECT_EQ(config.sched.integrity_max_kbps_ul, 64U) << "only of sessions with integrity";
  EXPECT_EQ(config.pdsch.mcs_table, McsTable::Qam256);
  EXPECT_EQ(config.csi.cqi_table, McsTable::Qam256);
  EXPECT_EQ(config.pusch.mcs_table, McsTable::Qam64);
  EXPECT_EQ(config.channels.size(), 2U);
  config = make_config(setup, std::nullopt, {}, std::nullopt, std::nullopt);
  EXPECT_EQ(config.pdsch.mcs_table, McsTable::Qam64);
  EXPECT_GT(config.sched.ambr_dl, uint64_t{10'000'000'000}) << "nobody has set a limit";
  EXPECT_EQ(config.channels.size(), 1U);
}

}  // namespace
}  // namespace gstack::ran::rrc::test
