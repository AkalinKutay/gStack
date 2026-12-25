// The association with the AMF and NG Setup (ran-protocols.md 7.1, TS 38.413 V17.15.0 8.7.1).

#include "tests/ran/ngap_proc/support.h"

namespace gstack::ran::ngap::test {
namespace {

class NgapAssociation : public NgapTest {
 protected:
  // The gNB has to connect after exactly `seconds` more of its own time.
  void expect_attempt_after(uint64_t seconds) {
    const size_t before = watched;
    pass(0);  // the wait counts from the first tick after the loss
    pass(seconds * kSecond - 1);
    run_quietly();
    EXPECT_EQ(watched, before) << "before " << seconds << " s";
    pass(1);
    EXPECT_EQ(watched, before + 1) << "after " << seconds << " s";
  }
  // The AMF refuses the association; the gNB has noticed after this.
  void let_attempt_fail() { run_quietly(); }

  Pdu setup_failure(std::optional<unsigned> time_to_wait) const {
    Pdu pdu{
        kUnsuccessful, procedure::kNgSetup, kReject, {{ie::kCause, kIgnore, cause(kUnknownPlmn)}}};
    if (time_to_wait) pdu.ies.push_back({ie::kTimeToWait, kIgnore, enumerated(*time_to_wait, 3)});
    return pdu;
  }
  bool association_ends() {
    return run_until([&] { return !amf.connected(); });
  }
};

TEST_F(NgapAssociation, SetupTellsTheAmfAboutTheCell) {
  amf.listen();
  Per node, name, areas;
  node.bits(0, 2).bits(0, 2).octets(kPlmn);
  node.bits(0, 1).bits(24 - 22, 4).octets({0x12, 0x34, 0x56});
  name.bits(0, 1).bits(5 - 1, 8).octets({'g', 'n', 'b', '-', '1'});
  areas.number(0, 1).bits(0, 2).number(0x000ABC, 3).bits(0, 4).bits(0, 2).octets(kPlmn);
  areas.number(1, 2).bits(0, 2);
  put(areas, Slice{1, {}});
  areas.bits(0, 2);
  put(areas, Slice{2, 0x0A0B0C});
  EXPECT_EQ(next(), (Pdu{kInitiating,
                         procedure::kNgSetup,
                         kReject,
                         {{ie::kGlobalRanNodeId, kReject, node.done()},
                          {ie::kRanNodeName, kIgnore, name.done()},
                          {ie::kSupportedTas, kReject, areas.done()},
                          {ie::kDefaultPagingDrx, kIgnore, enumerated(2, 2)}}}));
  EXPECT_TRUE(rrc.from_ngap.empty());

  amf.send(0, setup_response());
  const auto& available = rrc_gets<AmfAvailable>();
  // Those of the cell's PLMN, although the AMF named another one first
  EXPECT_EQ(available.guami.plmn.mnc, 1);
  EXPECT_EQ(available.guami.region, 0x81);
  EXPECT_EQ(available.guami.set, 0x201);
  EXPECT_EQ(available.guami.pointer, 0x21);
  ASSERT_EQ(available.slices.size(), 1U);
  EXPECT_EQ(available.slices[0].sst, 1);
  expect_silence();
  EXPECT_EQ(watched, 1U);
}

TEST_F(NgapAssociation, AttemptsAreFurtherAndFurtherApart) {
  step();
  EXPECT_EQ(watched, 1U);  // at once
  for (const unsigned seconds : {1U, 2U, 4U, 8U, 16U, 30U, 30U}) {
    let_attempt_fail();
    expect_attempt_after(seconds);
  }
  EXPECT_TRUE(rrc.from_ngap.empty());  // RRC has never had an AMF

  // NG Setup starts the series anew.
  let_attempt_fail();
  amf.listen();
  pass(0);
  pass(30 * kSecond);
  set_up_ng();
  amf.stop_listening();
  amf.abort();
  EXPECT_TRUE(rrc_gets<AmfLost>().release_all);
  expect_attempt_after(1);
  let_attempt_fail();
  expect_attempt_after(2);
}

// Neither a wrong address nor a missing network may end the attempts.
TEST_F(NgapAssociation, AttemptThatCannotEvenStart) {
  NgapConfig node = make_node();
  node.local_address.bytes = {192, 0, 2, 1};  // TEST-NET-1 (RFC 5737), on no interface
  size_t associations = 0;
  Ngap nowhere(make_cell(), node, [&](int) { ++associations; });
  nowhere.set_rrc(&rrc);
  for (uint64_t second = 0; second < 100; ++second) nowhere.tick(second * kSecond);
  nowhere.on_readable();
  EXPECT_EQ(associations, 0U);
}

TEST_F(NgapAssociation, NoAnswerToSetup) {
  amf.listen();
  EXPECT_EQ(next().procedure, procedure::kNgSetup);
  pass(0);
  pass(10 * kSecond - 1);
  run_quietly();
  EXPECT_TRUE(amf.connected());
  pass(1);
  EXPECT_TRUE(association_ends());
  expect_attempt_after(1);
  set_up_ng();
  EXPECT_EQ(amf.accepted, 2U);
  // The limit has gone with the answer.
  pass(20 * kSecond);
  run_quietly();
  EXPECT_TRUE(amf.connected());
}

TEST_F(NgapAssociation, SetupFailureWithTimeToWait) {
  amf.listen();
  next();
  amf.send(0, setup_failure(4));  // v20s
  EXPECT_TRUE(association_ends());
  expect_attempt_after(20);
  EXPECT_TRUE(rrc.from_ngap.empty());
  next();
  amf.send(0, setup_failure(0));  // v1s, less than the interval
  EXPECT_TRUE(association_ends());
  expect_attempt_after(2);
}

TEST_F(NgapAssociation, SetupFailureWithoutTimeToWait) {
  amf.listen();
  next();
  amf.send(0, setup_failure({}));
  EXPECT_TRUE(association_ends());
  expect_attempt_after(1);
}

TEST_F(NgapAssociation, SetupResponseThatCannotBeUsed) {
  amf.listen();
  next();
  Pdu response = setup_response();
  response.ies.erase(response.ies.begin() + 1);  // Served GUAMI List, mandatory with reject
  amf.send(0, response);
  EXPECT_TRUE(association_ends());
  EXPECT_TRUE(amf.received.empty());  // handled locally (10.3.5)
  expect_attempt_after(1);

  // An AMF without the PLMN of the cell should have refused (8.7.1.4).
  next();
  response = setup_response();
  Per other;
  other.bits(0, 4).bits(0, 2).octets(kOtherPlmn).number(0, 2).bits(0, 2);
  put(other, Slice{1, {}});
  response.ies.at(3).value = other.done();
  amf.send(0, response);
  EXPECT_TRUE(association_ends());
  expect_attempt_after(2);
  EXPECT_TRUE(rrc.from_ngap.empty());
}

TEST_F(NgapAssociation, OutcomesWithoutARequest) {
  amf.listen();
  set_up_ng();
  amf.send(0, setup_response());
  amf.send(0, setup_failure(4));
  expect_silence();
  EXPECT_TRUE(amf.connected());
  EXPECT_EQ(rrc.from_ngap.size(), 1U);
}

TEST_F(NgapAssociation, LossReleasesTheUes) {
  amf.listen();
  set_up_ng();
  const UeKey connected = make_active(0, 1);
  attach(1);
  for (const bool abort : {true, false}) {
    SCOPED_TRACE(abort);
    const size_t before = count<AmfAvailable>();
    abort ? amf.abort() : amf.shut_down();
    EXPECT_TRUE(rrc_gets<AmfLost>().release_all);
    EXPECT_EQ(count<AmfLost>(), before);
    // Until RRC has released them, its calls for the UEs lead to nothing.
    if (abort) {
      rrc.call([&](INgap& to) {
        const Octets nas = {0x7E};
        to.uplink_nas(connected, nas);
        to.nas_not_delivered(connected, nas, {});
        to.radio_capability(connected, nas);
        to.request_release(connected, {}, {});
      });
    }
    rrc.answer_all();
    EXPECT_EQ(rrc.ue_count(), 0U);
    pass(0);
    pass(kSecond);
    set_up_ng();
    expect_silence();
  }
  EXPECT_EQ(amf.accepted, 3U);
  const uint32_t old_id = ran_id_of(connected);
  attach(0, 2);
  EXPECT_NE(ran_id_of(connected), old_id);
}

// TS 38.412 V17.1.0 7: the AMF may start the association anew while the gNB still has it.
TEST_F(NgapAssociation, SecondConnectionIsALoss) {
  amf.listen();
  set_up_ng();
  const UeKey ue = make_active(0, 1);
  amf.restart();
  ASSERT_TRUE(run_until([&] { return count<AmfLost>() == 1; }));
  EXPECT_TRUE(last<AmfLost>().release_all);
  EXPECT_EQ(next().procedure, procedure::kNgSetup);
  EXPECT_EQ(watched, 1U);  // no other association
  rrc.answer_all();
  EXPECT_FALSE(rrc.knows(ue));
  amf.send(0, setup_response());
  ASSERT_TRUE(run_until([&] { return count<AmfAvailable>() == 2; }));
  expect_silence();
  attach(0, 2);
}

TEST_F(NgapAssociation, OneStreamIsNotEnough) {
  amf.listen(1);
  EXPECT_TRUE(run_until([&] { return amf.accepted == 1 && !amf.connected(); }));
  EXPECT_TRUE(amf.received.empty());
  EXPECT_TRUE(rrc.from_ngap.empty());
  expect_attempt_after(1);
}

TEST_F(NgapAssociation, UesShareTheStreams) {
  amf.listen(4);  // 0 and three for the UEs
  set_up_ng();
  for (uint16_t index = 0; index < 5; ++index) {
    rrc.attach({.ue = {UeIndex{index}, 1},
                .nas = {0x7E},
                .cause = EstablishmentCause::MoData,
                .selected_plmn = make_cell().plmn,
                .tmsi = {},
                .amf_set = {}});
    ASSERT_TRUE(run_until([&] { return !amf.received.empty(); }));
    const uint16_t stream = amf.received.front().stream;
    const Pdu message = next(stream);
    // Every new identifier is 32 more than the last one, plus one for the next index.
    const unsigned id = 33U * index;
    ASSERT_FALSE(message.ies.empty());
    EXPECT_EQ(message.ies.front(), (Ie{ie::kRanUeId, kReject, ran_id(id)}));
    EXPECT_EQ(stream, 1 + id % 3);
  }
}

TEST_F(NgapAssociation, MessageThatSctpDoesNotTake) {
  amf.listen();
  set_up_ng();
  const UeKey ue = make_active(0, 1);
  amf.stop_reading();
  // FakeRrc aborts if on_ngap() comes from inside the call.
  rrc.call([&](INgap& to) {
    for (int i = 0; i < 1000; ++i) to.uplink_nas(ue, Octets(9000));
  });
  EXPECT_EQ(count<AmfLost>(), 0U);
  ngap->tick(now_us);
  EXPECT_TRUE(rrc_gets<AmfLost>().release_all);
  rrc.answer_all();
  amf.abort();
  amf.stop_listening();
  expect_attempt_after(1);
}

// RRC may answer from inside on_ngap(). What it says there can end the association in the middle of
// the callback of the transport, which must not be destroyed there; it would abort.
class HastyRrc final : public IRrc {
 public:
  explicit HastyRrc(Ngap& ngap) : ngap_(ngap) {}
  void on_ngap(const NgapToRrc& message) override {
    EXPECT_FALSE(inside_) << "on_ngap() from inside a call to INgap";
    inside_ = true;
    if (std::holds_alternative<DownlinkNas>(message.msg)) {
      for (int i = 0; i < 1000; ++i) ngap_.uplink_nas(message.ue, Octets(9000));
    } else if (std::holds_alternative<AmfLost>(message.msg)) {
      ++lost;
      ngap_.context_released({UeIndex{0}, 1}, {});
    }
    inside_ = false;
  }
  void on_l2(const L2Event&) override {}
  void on_ul_srb(const RlcRxSdu&) override {}
  void on_up(const UpEvent&) override {}
  void tick(uint64_t) override {}
  void set_radio(bool) override {}
  void set_admission(bool) override {}
  void on_srb_sdu(UeKey, Lcid, const BufferView&) override {}
  void on_srb_integrity_failure(UeKey, Lcid) override {}
  void on_srb_stuck(UeKey, Lcid) override {}

  int lost = 0;

 private:
  Ngap& ngap_;
  bool inside_ = false;
};

TEST_F(NgapAssociation, EndsInsideACallback) {
  amf.listen();
  set_up_ng();
  const UeKey ue = attach(0);
  HastyRrc hasty(*ngap);
  ngap->set_rrc(&hasty);
  amf.stop_reading();
  amf_sends(ue, about(ue, kInitiating, procedure::kDownlinkNas, kIgnore,
                      {{ie::kNasPdu, kReject, nas({0x7E})}}));
  EXPECT_TRUE(run_until([&] { return hasty.lost == 1; }));
  amf.abort();
  // The transport is made anew afterwards.
  pass(0);
  pass(kSecond);
  EXPECT_EQ(watched, 2U);
  ngap->set_rrc(&rrc);
}

TEST_F(NgapAssociation, OtherPayloadProtocols) {
  amf.listen();
  next();
  amf.send(0, 66, build(setup_response()));  // NGAP over DTLS
  expect_silence();
  EXPECT_TRUE(rrc.from_ngap.empty());
}

}  // namespace
}  // namespace gstack::ran::ngap::test
