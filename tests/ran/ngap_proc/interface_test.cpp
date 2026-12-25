// The procedures of TS 38.413 V17.15.0 8.7 after NG Setup, and paging: nothing here is about one
// UE.

#include "tests/ran/ngap_proc/support.h"

namespace gstack::ran::ngap::test {
namespace {

class NgapInterface : public NgapTest {
 protected:
  NgapInterface() {
    amf.listen();
    set_up_ng();
  }

  Octets guamis(const std::vector<unsigned>& regions) const {  // Served GUAMI List
    Per out;
    out.number(regions.size() - 1, 1);
    for (const unsigned region : regions) {
      out.bits(0, 3);
      put_guami(out, kPlmn, region, 5, 6);
    }
    return out.done();
  }
  Octets plmn_support(const Octets& plmn, unsigned sst) const {
    Per out;
    out.bits(0, 4).bits(0, 2).octets(plmn).number(0, 2).bits(0, 2);
    put(out, Slice{sst, {}});
    return out.done();
  }
  Pdu amf_update(const std::vector<Ie>& ies) const {
    return {kInitiating, procedure::kAmfConfigurationUpdate, kReject, ies};
  }
  Pdu status(const Octets& plmn, unsigned region, unsigned set, unsigned pointer) const {
    Per out;
    out.number(0, 1).bits(0, 4);
    put_guami(out, plmn, region, set, pointer);
    return {kInitiating,
            procedure::kAmfStatusIndication,
            kIgnore,
            {{ie::kUnavailable, kReject, out.done()}}};
  }
  Pdu reset(const Octets& type) const {
    return {kInitiating,
            procedure::kNgReset,
            kReject,
            {{ie::kCause, kIgnore, cause(kOverloadedAmf)}, {ie::kResetType, kReject, type}}};
  }
  Pdu reset_acknowledge(const std::vector<Connection>& in) const {
    Pdu pdu{kSuccessful, procedure::kNgReset, kReject, {}};
    if (!in.empty()) pdu.ies.push_back({ie::kConnections, kIgnore, connections(in)});
    return pdu;
  }
};

// --- AMF Configuration Update (8.7.3) ---------------------------------------------------------

TEST_F(NgapInterface, AmfConfigurationUpdate) {
  const Pdu acknowledge{kSuccessful, procedure::kAmfConfigurationUpdate, kReject, {}};
  amf.send(0, amf_update({{ie::kServedGuamis, kReject, guamis({7, 8})},
                          {ie::kPlmnSupport, kReject, plmn_support(kPlmn, 3)}}));
  EXPECT_EQ(next(), acknowledge);
  const auto& available = rrc_gets<AmfAvailable>();
  EXPECT_EQ(available.guami.region, 7);
  ASSERT_EQ(available.slices.size(), 1U);
  EXPECT_EQ(available.slices[0].sst, 3);

  // What is missing stays as it is.
  amf.send(0, amf_update({{ie::kPlmnSupport, kReject, plmn_support(kPlmn, 4)}}));
  EXPECT_EQ(next(), acknowledge);
  EXPECT_EQ(rrc_gets<AmfAvailable>().guami.region, 7);
  EXPECT_EQ(last<AmfAvailable>().slices.at(0).sst, 4);
  amf.send(0, amf_update({{ie::kServedGuamis, kReject, guamis({9})}}));
  EXPECT_EQ(next(), acknowledge);
  EXPECT_EQ(rrc_gets<AmfAvailable>().guami.region, 9);
  EXPECT_EQ(last<AmfAvailable>().slices.at(0).sst, 4);
}

TEST_F(NgapInterface, AmfConfigurationUpdateWithoutOurPlmn) {
  amf.send(0, amf_update({{ie::kServedGuamis, kReject, guamis({7})},
                          {ie::kPlmnSupport, kReject, plmn_support(kOtherPlmn, 3)}}));
  EXPECT_EQ(next(), (Pdu{kUnsuccessful,
                         procedure::kAmfConfigurationUpdate,
                         kReject,
                         {{ie::kCause, kIgnore, cause(kUnknownPlmn)}}}));
  expect_silence();
  EXPECT_EQ(count<AmfAvailable>(), 1U);
  // Nothing of it was taken over.
  amf.send(0, amf_update({}));
  EXPECT_EQ(next().type, kSuccessful);
  EXPECT_EQ(rrc_gets<AmfAvailable>().guami.region, 0x81);
}

// --- AMF Status Indication (8.7.6), Overload (8.7.7, 8.7.8) -----------------------------------

TEST_F(NgapInterface, AmfStatusIndication) {
  amf.send(0, status(kPlmn, 0x81, 0x201, 0x22));  // not one of this AMF
  expect_silence();
  EXPECT_EQ(rrc.from_ngap.size(), 1U);

  amf.send(0, status(kPlmn, 0x81, 0x201, 0x21));
  EXPECT_EQ(rrc_gets<AmfAvailable>().guami.region, 1);  // it has another one
  amf.send(0, status(kOtherPlmn, 1, 2, 3));
  EXPECT_FALSE(rrc_gets<AmfLost>().release_all);
  expect_silence();
  EXPECT_TRUE(amf.connected());

  amf.send(0, amf_update({{ie::kServedGuamis, kReject, guamis({7})}}));
  EXPECT_EQ(next().type, kSuccessful);
  EXPECT_EQ(rrc_gets<AmfAvailable>().guami.region, 7);
}

TEST_F(NgapInterface, Overload) {
  const auto start = [](const std::vector<Ie>& ies) {
    return Pdu{kInitiating, procedure::kOverloadStart, kIgnore, ies};
  };
  // AMF Overload Response, Traffic Load Reduction Indication 99 %
  amf.send(0,
           start({{ie::kOverloadResponse, kReject, Per().bits(0, 1).bits(0, 1).bits(2, 2).done()},
                  {9, kIgnore, Per().bits(98, 7).done()}}));
  const ran::Overload overload = rrc_gets<ran::Overload>();
  EXPECT_TRUE(overload.active);
  EXPECT_EQ(overload.action, 2);
  EXPECT_EQ(overload.reduction_percent, 99);
  amf.send(0, start({}));  // replaces the first one (8.7.7.2)
  EXPECT_TRUE(rrc_gets<ran::Overload>().active);
  EXPECT_EQ(last<ran::Overload>().action, 0xFF);
  EXPECT_EQ(last<ran::Overload>().reduction_percent, 0);
  amf.send(0, {kInitiating, procedure::kOverloadStop, kReject, {}});
  EXPECT_FALSE(rrc_gets<ran::Overload>().active);
  expect_silence();
}

TEST_F(NgapInterface, NgSetupEndsAnOverload) {
  amf.send(0, {kInitiating, procedure::kOverloadStart, kIgnore, {}});
  EXPECT_TRUE(rrc_gets<ran::Overload>().active);
  amf.abort();
  rrc_gets<AmfLost>();
  pass(0);
  pass(kSecond);
  set_up_ng();
  ASSERT_GE(rrc.from_ngap.size(), 2U);
  const NgapToRrc& before = *(rrc.from_ngap.end() - 2);
  ASSERT_TRUE(std::holds_alternative<ran::Overload>(before.msg));
  EXPECT_FALSE(std::get<ran::Overload>(before.msg).active);
}

// --- Paging (8.5.1) ---------------------------------------------------------------------------

TEST_F(NgapInterface, Paging) {
  Per identity;  // AMF Set ID 0x201, AMF Pointer 0x21
  identity.bits(0, 1).bits(0, 2).bits(0x201, 10).bits(0x21, 6).number(0xDEADBEEF, 4);
  const auto paging = [&](const Octets& plmn, const std::vector<unsigned>& tacs) {
    Per areas;
    areas.bits(tacs.size() - 1, 4);
    for (const unsigned tac : tacs) {
      areas.bits(0, 2);
      put_tai(areas, plmn, tac);
    }
    return Pdu{kInitiating,
               procedure::kPaging,
               kIgnore,
               {{ie::kPagingIdentity, kIgnore, identity.done()},
                {ie::kPagingDrx, kIgnore, enumerated(1, 2)},
                {ie::kPagingAreas, kIgnore, areas.done()},
                {52, kIgnore, enumerated(7, 3)}}};  // Paging Priority
  };
  amf.send(0, paging(kPlmn, {1, 0xABC}));
  const auto& request = rrc_gets<PagingRequest>();
  EXPECT_EQ(request.tmsi.amf_set, 0x201);
  EXPECT_EQ(request.tmsi.amf_pointer, 0x21);
  EXPECT_EQ(request.tmsi.tmsi, 0xDEADBEEF);
  EXPECT_EQ(request.cycle_frames, 64);
  EXPECT_EQ(request.priority, 8);

  amf.send(0, paging(kPlmn, {1, 2}));
  amf.send(0, paging(kOtherPlmn, {0xABC}));
  expect_silence();
  EXPECT_EQ(count<PagingRequest>(), 1U);  // the cell is not in those areas
  Pdu anywhere = paging(kPlmn, {1});
  anywhere.ies.erase(anywhere.ies.begin() + 2);
  amf.send(0, anywhere);
  ASSERT_TRUE(run_until([&] { return count<PagingRequest>() == 2; }));
}

// --- NG Reset (8.7.4) -------------------------------------------------------------------------

TEST_F(NgapInterface, ResetOfEverything) {
  const UeKey first = make_active(3, 1);
  const UeKey second = attach(4);
  amf.send(0, reset(reset_all()));
  const auto& order = rrc_gets<ResetUes>();
  EXPECT_TRUE(order.all);
  EXPECT_EQ(order.cause.group, NgapCause::Group::Misc);
  EXPECT_EQ(order.cause.value, 0);
  // Its tunnels have to be free first (8.7.4.2.1).
  expect_silence();
  rrc.call([&](INgap& to) { to.uplink_nas(first, Octets{0x7E}); });
  expect_silence();  // the connection has ended
  rrc.answer_all();
  EXPECT_EQ(next(), reset_acknowledge({}));
  expect_silence();
  EXPECT_FALSE(rrc.knows(first) || rrc.knows(second));
  attach(3, 2);
}

TEST_F(NgapInterface, ResetOfSomeUes) {
  const UeKey stays = make_active(0);
  const UeKey by_both = make_active(1);
  const UeKey by_ran = attach(2);
  const UeKey by_amf = make_active(3);
  const std::vector<Connection> named = {{amf_id_of(by_amf), {}},
                                         {{}, 0xFFFF0000},  // unknown
                                         {{}, {}},
                                         {{}, ran_id_of(by_ran)},
                                         {amf_id_of(by_both), ran_id_of(by_both)},
                                         {amf_id_of(by_both), ran_id_of(stays)}};  // of nobody
  amf.send(0, reset(reset_part(named)));
  const auto& order = rrc_gets<ResetUes>();
  EXPECT_FALSE(order.all);
  EXPECT_EQ(order.ues, (std::vector<UeKey>{by_both, by_ran, by_amf}));
  expect_silence();
  rrc.answer_all();
  EXPECT_EQ(next(), reset_acknowledge(named));  // in the same order, with the unknown ones
  expect_silence();
  ASSERT_TRUE(rrc.knows(stays));
  send_downlink_nas(stays);
}

TEST_F(NgapInterface, ResetOfUnknownUes) {
  const UeKey stays = make_active(0);
  amf.send(0, reset(reset_part({{77, 78}})));
  EXPECT_FALSE(rrc_gets<ResetUes>().all);
  EXPECT_TRUE(last<ResetUes>().ues.empty());
  EXPECT_EQ(next(), reset_acknowledge({{77, 78}}));
  EXPECT_TRUE(rrc.knows(stays));
}

TEST_F(NgapInterface, ResetWhileAnotherOneIsOpen) {
  const UeKey first = make_active(0);
  const UeKey second = make_active(1);
  amf.send(0, reset(reset_part({{{}, ran_id_of(first)}})));
  rrc_gets<ResetUes>();
  amf.send(0, reset(reset_part({{{}, ran_id_of(second)}})));
  rrc_gets<ResetUes>();
  expect_silence();
  rrc.answer_next();
  EXPECT_EQ(next(), reset_acknowledge({{{}, ran_id_of(first)}}));
  expect_silence();
  rrc.answer_next();
  EXPECT_EQ(next(), reset_acknowledge({{{}, ran_id_of(second)}}));
}

// RRC releases the UE once, for both.
TEST_F(NgapInterface, TwoResetsOfOneUe) {
  const UeKey ue = make_active(0);
  const UeKey other = make_active(1);
  const std::vector<Connection> first = {{{}, ran_id_of(ue)}, {{}, ran_id_of(other)}},
                                second = {{amf_id_of(ue), {}}};
  amf.send(0, reset(reset_part(first)));
  rrc_gets<ResetUes>();
  amf.send(0, reset(reset_part(second)));
  EXPECT_TRUE(rrc_gets<ResetUes>().ues.empty());
  rrc.call([&](INgap& to) { to.context_released(ue, {}); });
  expect_silence();  // the first one waits for the other UE
  rrc.call([&](INgap& to) { to.context_released(other, {}); });
  EXPECT_EQ(next(), reset_acknowledge(first));
  EXPECT_EQ(next(), reset_acknowledge(second));
}

TEST_F(NgapInterface, ResetOfUnknownUesWaitsForTheOneBefore) {
  const UeKey ue = make_active(0);
  amf.send(0, reset(reset_part({{{}, ran_id_of(ue)}})));
  rrc_gets<ResetUes>();
  amf.send(0, reset(reset_part({{77, 78}})));
  rrc_gets<ResetUes>();
  expect_silence();
  rrc.answer_all();
  EXPECT_EQ(next(), reset_acknowledge({{{}, ran_id_of(ue)}}));
  EXPECT_EQ(next(), reset_acknowledge({{77, 78}}));
}

// A reset aborts the other procedures of the UE; the association may end before it is answered.
TEST_F(NgapInterface, ResetAndThenLoss) {
  const UeKey ue = attach(0);
  amf_sends(ue, context_setup_request(ue));
  rrc_gets<ContextSetupRequest>();
  amf.send(0, reset(reset_all()));
  rrc_gets<ResetUes>();
  rrc.answer_next();  // the context setup
  expect_silence();
  amf.abort();
  rrc_gets<AmfLost>();
  pass(0);
  pass(kSecond);
  set_up_ng();
  rrc.answer_all();
  expect_silence();
}

// The gNB resets a connection that RRC has given up on its own.
TEST_F(NgapInterface, ResetByTheGnb) {
  const UeKey known = make_active(0, 1);
  rrc.call([&](INgap& to) { to.context_released(known, std::vector<PduSessionId>{1}); });
  EXPECT_EQ(next(), gnb_reset(kNgranReason, {amf_id_of(known), ran_id_of(known)}));
  amf.send(0, reset_acknowledge({{amf_id_of(known), ran_id_of(known)}}));
  const UeKey unknown = attach(1);  // the AMF has not answered it
  rrc.call([&](INgap& to) { to.context_released(unknown, {}); });
  EXPECT_EQ(next(), gnb_reset(kNgranReason, {{}, ran_id_of(unknown)}));
  // The AMF may not be able to carry it out.
  amf.send(0, {kInitiating,
               procedure::kErrorIndication,
               kIgnore,
               {{ie::kCause, kIgnore, cause(kSemantic)}}});
  expect_silence();
  EXPECT_TRUE(amf.connected());
}

// --- Before NG Setup --------------------------------------------------------------------------

// NG Setup is the first procedure (8.7.1.1); 10.4 tells what becomes of the others.
TEST_F(NgapTest, NothingComesBeforeNgSetup) {
  amf.listen();
  next();
  const Cause why = kIncompatibleState;
  amf.send(0, {kInitiating, procedure::kAmfConfigurationUpdate, kReject, {}});
  EXPECT_EQ(next(), (Pdu{kUnsuccessful,
                         procedure::kAmfConfigurationUpdate,
                         kReject,
                         {{ie::kCause, kIgnore, cause(why)}}}));
  for (const uint8_t code : {procedure::kNgReset, procedure::kOverloadStart}) {
    std::vector<Ie> ies;
    if (code == procedure::kNgReset) {
      ies = {{ie::kCause, kIgnore, cause(kOverloadedAmf)}, {ie::kResetType, kReject, reset_all()}};
    }
    amf.send(0, {kInitiating, code, kReject, ies});
    EXPECT_EQ(next(), error_indication({}, {}, why, Diagnostics{code, 0, {}, {}}));
  }
  EXPECT_TRUE(rrc.from_ngap.empty());
  amf.send(0, setup_response());
  rrc_gets<AmfAvailable>();
}

}  // namespace
}  // namespace gstack::ran::ngap::test
