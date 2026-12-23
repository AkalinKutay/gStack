#include "tests/core/fakes/fake_upf.h"

#include <gtest/gtest.h>

#include <vector>

namespace gstack::core::fakes {
namespace {

using Packet = FakeUserPlane::Packet;
using Verdict = FakeUserPlane::Verdict;

constexpr Ipv4 kPcscf{0x0A2E0001};
constexpr Ipv4 kPeer{0x0A2E0003};
constexpr GtpTunnel kGnb{{0x7F000002}, 77};
constexpr Packet kSip{kPcscf};

// The rules of an ims session after its setup (core-network.md 6.4): SIP on QFI 5, only with the
// P-CSCF.
SessionRules ims_rules(uint32_t ue_ip = 0x0A2E0002) {
  SessionRules rules;
  rules.dnn_index = 1;
  rules.ue_ip = {ue_ip};
  Qer ambr;
  ambr.id = 1;
  ambr.session_ambr = true;
  rules.qers = {ambr};
  for (const Direction direction : {Direction::ul, Direction::dl}) {
    Pdr pdr;
    pdr.id = direction == Direction::ul ? 1 : 2;
    pdr.direction = direction;
    pdr.qfi = 5;
    pdr.filter.remote_ip = kPcscf;
    pdr.qer_id = 1;
    rules.pdrs.push_back(pdr);
  }
  return rules;
}

Pdr voice_pdr(uint16_t id, Direction direction) {
  Pdr pdr;
  pdr.id = id;
  pdr.precedence = 10;
  pdr.direction = direction;
  pdr.qfi = 2;
  pdr.filter.remote_ip = kPeer;
  pdr.filter.protocol = 17;
  (direction == Direction::ul ? pdr.filter.remote_port : pdr.filter.local_port) = 4000;
  pdr.qer_id = 2;
  return pdr;
}

class FakeUserPlaneTest : public testing::Test {
 protected:
  FakeUserPlaneTest() { upf_.set_report_sink(&smf_); }
  UpSessionInfo change(UpSessionId id, const RuleUpdate& update) {
    return upf_.modify(id, update).value();
  }

  FakeCore core_;
  FakeUserPlane upf_{core_};
  FakeUpReportSink smf_{core_};
};

TEST_F(FakeUserPlaneTest, WaitingPacketsAreReportedOnceAndSentInOrder) {
  const UpSessionInfo session = upf_.establish(ims_rules()).value();
  EXPECT_EQ(upf_.downlink(session.id, {kPcscf, 17, 1, 1}), Verdict::buffered);
  EXPECT_EQ(upf_.downlink(session.id, {kPcscf, 17, 2, 2}), Verdict::buffered);
  EXPECT_TRUE(smf_.downlink_data.empty());
  core_.run_events();
  ASSERT_EQ(smf_.downlink_data.size(), 1U);
  EXPECT_EQ(smf_.downlink_data[0].qfi, 5);

  RuleUpdate forward;
  forward.dl = DlForwarding{DlAction::forward, kGnb};
  EXPECT_EQ(change(session.id, forward).cn.teid, session.cn.teid);
  ASSERT_EQ(upf_.delivered.size(), 2U);
  EXPECT_EQ(upf_.delivered[0].packet.local_port, 1);
  EXPECT_EQ(upf_.delivered[1].packet.local_port, 2);
  EXPECT_EQ(upf_.delivered[0].gnb.teid, 77U);
  EXPECT_EQ(upf_.buffered(session.id), 0U);
  EXPECT_EQ(upf_.downlink(session.id, kSip), Verdict::passed);
  EXPECT_EQ(upf_.usage(session.id).dl_packets, 3U);
  EXPECT_EQ(upf_.usage(session.id).dl_bytes, 300U);
}

TEST_F(FakeUserPlaneTest, AnEmptiedBufferReportsTheNextPacketAgain) {
  // core-network.md 6.4: the UE did not answer the paging.
  const UpSessionId id = upf_.establish(ims_rules()).value().id;
  upf_.downlink(id, kSip);
  core_.run_events();
  RuleUpdate drop;
  drop.drop_buffer = true;
  change(id, drop);
  EXPECT_EQ(upf_.usage(id).dropped, 1U);
  upf_.downlink(id, kSip);
  core_.run_events();
  EXPECT_EQ(smf_.downlink_data.size(), 2U);
}

TEST_F(FakeUserPlaneTest, RulesDecideByFilterQfiAndGate) {
  const UpSessionId id = upf_.establish(ims_rules()).value().id;
  const Packet rtp{kPeer, 17, 4000, 4000};
  EXPECT_EQ(upf_.uplink(id, 5, kSip), Verdict::passed);
  EXPECT_EQ(upf_.uplink(id, 5, rtp), Verdict::dropped);
  EXPECT_EQ(upf_.uplink(id, 2, rtp), Verdict::dropped);

  RuleUpdate voice;
  Qer qer;
  qer.id = 2;
  qer.dl_open = false;
  voice.put_qers = {qer};
  voice.put_pdrs = {voice_pdr(3, Direction::ul)};
  change(id, voice);
  EXPECT_EQ(upf_.uplink(id, 2, rtp), Verdict::passed);
  EXPECT_EQ(upf_.uplink(id, 2, kSip), Verdict::dropped);  // other traffic must not use the flow
  EXPECT_EQ(upf_.uplink(id, 5, rtp), Verdict::dropped);
  EXPECT_EQ(upf_.uplink(id, 2, {kPeer, 17, 4001, 4000}), Verdict::dropped);
  EXPECT_EQ(upf_.uplink(id, 2, {kPeer, 6, 4000, 4000}), Verdict::dropped);
  EXPECT_EQ(upf_.downlink(id, rtp), Verdict::dropped);  // no DL rule before the gNB accepted

  RuleUpdate downlink;
  downlink.dl = DlForwarding{DlAction::forward, kGnb};
  downlink.put_pdrs = {voice_pdr(4, Direction::dl)};
  change(id, downlink);
  EXPECT_EQ(upf_.downlink(id, rtp), Verdict::dropped);  // the gate is closed
  qer.dl_open = true;
  RuleUpdate open;
  open.put_qers = {qer};
  change(id, open);
  EXPECT_EQ(upf_.downlink(id, {kPeer, 17, 1, 4000}), Verdict::passed);
  EXPECT_EQ(upf_.delivered.back().qfi, 2);
  EXPECT_EQ(upf_.rules(id).qers.size(), 2U);

  RuleUpdate remove;
  remove.remove_pdrs = {3, 4};
  remove.remove_qers = {2};
  change(id, remove);
  EXPECT_EQ(upf_.downlink(id, rtp), Verdict::dropped);
  EXPECT_EQ(upf_.rules(id).pdrs.size(), 2U);
}

TEST_F(FakeUserPlaneTest, TheRuleWithTheLowestPrecedenceValueWins) {
  SessionRules rules = ims_rules();
  Pdr first = rules.pdrs[0];
  first.id = 9;
  first.precedence = 10;
  first.qfi = 7;
  rules.pdrs.push_back(first);
  const UpSessionId id = upf_.establish(rules).value().id;
  EXPECT_EQ(upf_.uplink(id, 7, kSip), Verdict::passed);
  EXPECT_EQ(upf_.uplink(id, 5, kSip), Verdict::dropped);
}

TEST_F(FakeUserPlaneTest, ANewTeidReplacesTheOldOne) {
  const UpSessionInfo session = upf_.establish(ims_rules()).value();
  RuleUpdate update;
  update.new_ul_teid = true;
  update.session_ambr = BitRates{5, 6};
  const UpSessionInfo changed = change(session.id, update);
  EXPECT_EQ(changed.id, session.id);
  EXPECT_NE(changed.cn.teid, session.cn.teid);
  EXPECT_EQ(upf_.cn_tunnel(session.id).teid, changed.cn.teid);
  EXPECT_EQ(upf_.rules(session.id).session_ambr.ul, 6U);
}

TEST_F(FakeUserPlaneTest, FaultsAndLimitsLeaveTheRulesAlone) {
  upf_.max_sessions = 1;
  upf_.establish_faults.fail(Errc::no_resource);
  EXPECT_EQ(upf_.establish(ims_rules()).error().code, Errc::no_resource);
  const UpSessionId id = upf_.establish(ims_rules()).value().id;
  EXPECT_EQ(upf_.establish(ims_rules(0x0A2E0004)).error().code, Errc::no_resource);
  upf_.modify_faults.fail(Errc::internal);
  RuleUpdate remove;
  remove.remove_pdrs = {1};
  EXPECT_EQ(upf_.modify(id, remove).error().code, Errc::internal);
  EXPECT_EQ(upf_.rules(id).pdrs.size(), 2U);
  upf_.release(id);
  EXPECT_EQ(upf_.session_count(), 0U);
  EXPECT_NE(upf_.establish(ims_rules()).value().id, id);
}

TEST_F(FakeUserPlaneTest, ReportsMayOutliveTheSession) {
  const UpSessionId id = upf_.establish(ims_rules()).value().id;
  upf_.downlink(id, kSip);
  upf_.receive_error_indication(id);
  upf_.release(id);
  EXPECT_EQ(core_.run_events(), 2U);
  EXPECT_EQ(smf_.downlink_data.size(), 1U);
  EXPECT_EQ(smf_.error_indications, std::vector{id});
}

TEST_F(FakeUserPlaneTest, MisuseAborts) {
  const UpSessionId id = upf_.establish(ims_rules()).value().id;
  EXPECT_DEATH((void)upf_.establish(ims_rules()), "one UE address");
  EXPECT_DEATH((void)upf_.establish(ims_rules(0)), "without a UE address");
  SessionRules rules = ims_rules(0x0A2E0004);
  rules.pdrs[1].id = 1;
  EXPECT_DEATH((void)upf_.establish(rules), "not unique");
  rules = ims_rules(0x0A2E0004);
  rules.pdrs[0].qfi = 64;
  EXPECT_DEATH((void)upf_.establish(rules), "QFI");
  rules.pdrs[0].qfi = 5;
  rules.pdrs[0].qer_id = 9;
  EXPECT_DEATH((void)upf_.establish(rules), "unknown QER");
  rules.pdrs[0].qer_id = 0;  // forgotten: the flow would have no AMBR
  EXPECT_DEATH((void)upf_.establish(rules), "unknown QER");
  rules.qers.push_back({});
  EXPECT_DEATH((void)upf_.establish(rules), "0 is not a QER id");

  const RuleUpdate nothing;
  RuleUpdate update;
  update.dl = DlForwarding{DlAction::forward, {}};
  EXPECT_DEATH((void)upf_.modify(id, update), "gNB tunnel");
  update.dl = DlForwarding{DlAction::buffer, kGnb};
  EXPECT_DEATH((void)upf_.modify(id, update), "gNB tunnel");
  update = {};
  update.remove_pdrs = {9};
  EXPECT_DEATH((void)upf_.modify(id, update), "unknown rule");
  update = {};
  update.remove_qers = {1};
  EXPECT_DEATH((void)upf_.modify(id, update), "unknown QER");
  EXPECT_DEATH((void)upf_.modify({9}, nothing), "unknown user plane session");
  EXPECT_DEATH(upf_.release({9}), "unknown user plane session");
}

}  // namespace
}  // namespace gstack::core::fakes
