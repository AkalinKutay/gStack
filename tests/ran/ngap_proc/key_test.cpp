// K_gNB is in the memory of the gNB no longer than RRC needs it: nothing that a message of the AMF
// goes through on its way keeps a copy (ran-protocols.md 10.4).

#include <algorithm>
#include <string>

#include "tests/common/memory_search.h"
#include "tests/ran/ngap_proc/support.h"

namespace gstack::ran::ngap::test {
namespace {

using gstack::test::HiddenSecret;

// RRC that keeps nothing. FakeRrc has a copy of every message.
class ForgetfulRrc final : public IRrc {
 public:
  explicit ForgetfulRrc(const HiddenSecret& key) : key_(key) {}
  void on_ngap(const NgapToRrc& message) override {
    ++messages;
    if (std::holds_alternative<ContextSetupRequest>(message.msg) ||
        std::holds_alternative<ContextModificationRequest>(message.msg)) {
      ++keys;
      // Two halves in the message for RRC, two in the one that SCTP still has. What the codec and
      // NGAP had on the stack or in the heap is gone already.
      EXPECT_EQ(key_.traces(), 4U);
    }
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

  int messages = 0, keys = 0;

 private:
  const HiddenSecret& key_;
};

class NgapKeys : public NgapTest {
 protected:
  NgapKeys() { amf.listen(); }

  // The message with the secret in the place of its Security Key. The AMF of the test is in the
  // same process, so the octets with the secret exist only while they are sent.
  void send_with_key(uint16_t stream, const Pdu& pdu) {
    const Octets placeholder = pdu.value(ie::kSecurityKey);
    ASSERT_EQ(placeholder.size(), HiddenSecret::kSize);
    Octets octets = build(pdu);
    const auto place =
        std::search(octets.begin(), octets.end(), placeholder.begin(), placeholder.end());
    ASSERT_NE(place, octets.end());
    key.reveal({&*place, HiddenSecret::kSize});
    amf.send(stream, kPpid, octets);
    HiddenSecret::wipe(octets);
  }
  // The same about a UE; it has to reach RRC `times` times.
  void expect_no_trace(UeKey ue, const Pdu& pdu, int times) {
    ForgetfulRrc forgetful(key);
    ngap->set_rrc(&forgetful);
    send_with_key(stream_of(ue), pdu);
    if (times != 0) {
      EXPECT_TRUE(run_until([&] { return forgetful.keys == times; }));
    }
    run_quietly();
    EXPECT_EQ(forgetful.keys, times);
    EXPECT_EQ(key.traces(), 0U);
    ngap->set_rrc(&rrc);
  }

  const HiddenSecret key{7};
};

TEST_F(NgapKeys, InitialContextSetup) {
  set_up_ng();
  uint16_t index = 0;
  // With a long capability the message comes in parts, and what holds it grows.
  for (const size_t capability : {size_t{3}, size_t{40'000}, size_t{100'000}}) {
    SCOPED_TRACE(capability);
    const UeKey ue = attach(index++);
    expect_no_trace(
        ue,
        context_setup_request(ue, {{ie::kUeCapability, kIgnore, nas(Octets(capability, 5))}},
                              sessions_to_set_up({{1, setup_request_transfer(1)}})),
        1);
  }
}

TEST_F(NgapKeys, ContextModification) {
  set_up_ng();
  const UeKey ue = make_active(0, 1);
  expect_no_trace(ue,
                  about(ue, kInitiating, procedure::kContextModification, kReject,
                        {{ie::kSecurityKey, kReject, Octets(32, 0xA5)}}),
                  1);
}

// RRC gets nothing: the request does not fit the state, or an IE is wrong.
TEST_F(NgapKeys, RefusedRequests) {
  set_up_ng();
  const UeKey ue = make_active(0);
  expect_no_trace(ue, context_setup_request(ue), 0);
  Pdu faulty = context_setup_request(ue);
  faulty.ies.erase(faulty.ies.begin() + 2);  // GUAMI
  expect_no_trace(ue, faulty, 0);
  faulty = about(ue, kInitiating, procedure::kContextModification, kReject,
                 {{ie::kSecurityKey, kReject, Octets(32, 0xA5)}, {9999, kReject, {0x00}}});
  expect_no_trace(ue, faulty, 0);
}

// The octets behind the message make it a transfer syntax error, when all of it has been read.
TEST_F(NgapKeys, DamagedMessage) {
  set_up_ng();
  const UeKey ue = attach(0);
  Pdu damaged = context_setup_request(ue);
  damaged.ies.push_back({ie::kNasPdu, kIgnore, {0x05, 0x7E}});  // shorter than its length says
  expect_no_trace(ue, damaged, 0);
}

// The gNB ends the association while such a message still waits in the socket.
TEST_F(NgapKeys, MessageThatNobodyReads) {
  EXPECT_EQ(next().procedure, procedure::kNgSetup);
  amf.send(
      0,
      {kUnsuccessful, procedure::kNgSetup, kReject, {{ie::kCause, kIgnore, cause(kUnknownPlmn)}}});
  Pdu request{kInitiating,
              procedure::kInitialContextSetup,
              kReject,
              {{ie::kSecurityKey, kReject, Octets(32, 0xA5)}}};
  send_with_key(1, request);
  EXPECT_TRUE(run_until([&] { return !amf.connected(); }));
  EXPECT_EQ(key.traces(), 0U);
}

}  // namespace
}  // namespace gstack::ran::ngap::test
