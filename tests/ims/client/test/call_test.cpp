// The call flow of ims.md 3.2 from both ends, against handwritten messages.
#include "tests/ims/client/call.h"

#include <fmt/format.h>
#include <gtest/gtest.h>

#include <chrono>
#include <string>
#include <string_view>
#include <vector>

#include "tests/ims/client/sdp.h"
#include "tests/ims/client/test/fake_network.h"
#include "tests/ims/client/text.h"

namespace gstack::ims_client {
namespace {

using std::chrono::milliseconds;
using std::chrono::seconds;
using Lines = std::vector<std::string>;

constexpr std::string_view kNoResources =
    "a=curr:qos local none\r\na=curr:qos remote none\r\na=des:qos mandatory local sendrecv\r\n"
    "a=des:qos mandatory remote sendrecv\r\na=conf:qos remote sendrecv\r\n";
constexpr std::string_view kAllResources =
    "a=curr:qos local sendrecv\r\na=curr:qos remote sendrecv\r\n"
    "a=des:qos mandatory local sendrecv\r\na=des:qos mandatory remote sendrecv\r\n";

// The other phone: AMR-WB on 10.46.0.11, port 50000.
std::string peer_sdp(std::string_view attributes, std::string_view codec = "AMR-WB/16000/1") {
  return fmt::format(
      "v=0\r\no=- 5 1 IN IP4 10.46.0.11\r\ns=-\r\nc=IN IP4 10.46.0.11\r\nt=0 0\r\n"
      "m=audio 50000 RTP/AVP 104 105\r\nb=AS:41\r\nb=RS:600\r\nb=RR:2000\r\n"
      "a=rtpmap:104 {}\r\na=rtpmap:105 telephone-event/16000\r\na=fmtp:105 0-15\r\n{}",
      codec, attributes);
}

AudioMedia audio_of(const SipMessage& message) {
  const Result<SessionDescription> sdp = parse_sdp(message.body());
  EXPECT_TRUE(sdp) << message.body();
  return sdp ? sdp.value().audio : AudioMedia{};
}

bool contains(const std::string& text, std::string_view part) {
  return text.find(part) != std::string::npos;
}

class CallTest : public ClientTest {
 protected:
  CallTest() { config_.subscribe = false; }
  void SetUp() override {
    start();
    register_ue();
  }
  void restart() {
    start();
    network_.sas.clear();
    register_ue();
  }

  std::string next_event() {
    if (events_.empty()) return "no event";
    std::string line = events_.front().second;
    events_.erase(events_.begin());
    return line;
  }
  bool happened(std::string_view name) { return event(name).has_value(); }
};

// ---------------------------------------------------------------------------------------------

class CallerTest : public CallTest {
 protected:
  // Record-Route with one entry per side of each CSCF; the last one is our P-CSCF with port_ps
  // (TS 24.229, 5.2.6.3.4).
  static std::string dialog_headers(std::string_view tag = "b") {
    return fmt::format(
        "To: <sip:b@ims.test>;tag={}\r\nContact: <sip:u2@10.46.0.11:5070>\r\n"
        "Record-Route: <sip:10.46.0.9:6100;lr>, <sip:127.0.0.1:5061;lr>\r\n"
        "Record-Route: <sip:10.46.0.1:6100;lr>\r\n",
        tag);
  }
  static std::string reliable(int rseq, std::string_view tag = "b", bool preconditions = true) {
    return dialog_headers(tag) + fmt::format("Require: 100rel{}\r\nRSeq: {}\r\n",
                                             preconditions ? ", precondition" : "", rseq);
  }

  // Up to the PRACK for a 183 with an answer.
  Sent dial_until_prack(std::string_view command = "call sip:b@ims.test") {
    execute(command);
    invite_ = expect("INVITE");
    reply(invite_, "100 Trying");
    reply(invite_, "183 Session Progress", reliable(20), peer_sdp(kNoResources));
    return expect("PRACK");
  }

  void establish() {
    execute("call sip:b@ims.test preconditions=off");
    invite_ = expect("INVITE");
    reply(invite_, "200 OK", dialog_headers(), peer_sdp(""));
    expect("ACK");
    ASSERT_TRUE(happened("established"));
  }

  // A request of the called side in the dialog.
  void deliver_in_dialog(std::string_view method, int cseq, const std::string& headers = "",
                         const std::string& body = "") {
    deliver(fmt::format("{0} sip:u1@10.46.0.10:5070 SIP/2.0\r\n"
                        "Via: SIP/2.0/UDP 10.46.0.1:6100;branch=z9hG4bK{0}{1}\r\n"
                        "From: <sip:b@ims.test>;tag=b\r\nTo: {2}\r\nCall-ID: {3}\r\n"
                        "CSeq: {1} {0}\r\n{4}Content-Length: {5}\r\n\r\n{6}",
                        method, cseq, invite_.message.header_or("From", ""),
                        invite_.message.header_or("Call-ID", ""), headers, body.size(), body),
            protected_flow());
  }

  Sent invite_{{}, SipMessage::request("x", "x")};
};

// Row 1.
TEST_F(CallerTest, InviteOffersSpeechAndPreconditions) {
  execute("call 07700-900.456");
  const SipMessage m = expect("INVITE").message;
  EXPECT_EQ(m.uri(), "sip:07700-900.456;phone-context=ims.test@ims.test;user=phone");
  EXPECT_TRUE(m.lists_token("Supported", "100rel"));
  EXPECT_TRUE(m.lists_token("Supported", "precondition"));
  EXPECT_FALSE(m.lists_token("Require", "precondition"));  // TS 24.229, 5.1.3.1
  EXPECT_TRUE(m.lists_token("Require", "sec-agree"));
  EXPECT_EQ(m.header_or("P-Preferred-Service", ""), "urn:urn-7:3gpp-service.ims.icsi.mmtel");
  EXPECT_EQ(m.header_or("P-Preferred-Identity", ""), "<sip:+447700900123@ims.test>");
  EXPECT_TRUE(contains(m.header_or("Accept-Contact", ""), "3gpp-service.ims.icsi.mmtel"));
  EXPECT_TRUE(contains(m.header_or("Contact", ""), ";audio"));
  EXPECT_FALSE(contains(m.header_or("Contact", ""), "expires"));
  EXPECT_FALSE(contains(m.header_or("Contact", ""), "sip.instance"));  // 5.1.2A.1.1
  EXPECT_EQ(m.header_or("P-Access-Network-Info", ""), "3GPP-NR-TDD");

  const AudioMedia audio = audio_of(m);
  EXPECT_EQ(audio.port, 49152);
  ASSERT_EQ(audio.payload_types.size(), 3U);
  EXPECT_EQ(audio.payload_types[0].encoding, "EVS/16000/1");
  EXPECT_EQ(audio.payload_types[1].encoding, "AMR-WB/16000/1");
  EXPECT_EQ(audio.payload_types[2].encoding, "telephone-event/16000");
  EXPECT_EQ(audio.bandwidth_kbps, 42U);
  EXPECT_TRUE(audio.rtcp_sender_bps && audio.rtcp_receiver_bps);
  EXPECT_EQ(audio.direction, Direction::sendrecv);
  ASSERT_TRUE(audio.preconditions);
  EXPECT_FALSE(audio.preconditions->local_ready);
  EXPECT_FALSE(audio.preconditions->remote_ready);
  EXPECT_EQ(audio.preconditions->remote_strength, "optional");
  EXPECT_FALSE(audio.preconditions->confirm_remote);  // 6.1.2
}

// Rows 4 to 10.
TEST_F(CallerTest, WholeCallWithPreconditions) {
  const Sent prack = dial_until_prack();
  EXPECT_EQ(prack.message.uri(), "sip:u2@10.46.0.11:5070");
  EXPECT_EQ(prack.message.header_or("RAck", ""),
            fmt::format("20 {} INVITE", invite_.message.cseq()->number));
  EXPECT_EQ(prack.message.cseq()->number, invite_.message.cseq()->number + 1);
  EXPECT_EQ(
      prack.message.headers("Route"),  // reversed (RFC 3261, 12.1.2)
      (Lines{"<sip:10.46.0.1:6100;lr>", "<sip:127.0.0.1:5061;lr>", "<sip:10.46.0.9:6100;lr>"}));
  EXPECT_TRUE(prack.message.body().empty());
  network_.advance(milliseconds(0));  // our QoS flow is there
  expect_silence();                   // but the PRACK has no answer yet
  reply(prack, "200 OK");

  const Sent update = expect("UPDATE");
  EXPECT_TRUE(update.message.lists_token("Require", "precondition"));
  const AudioMedia offer = audio_of(update.message);
  ASSERT_EQ(offer.payload_types.size(), 2U);  // NG.114, 2.2.5: only the selected codec
  EXPECT_EQ(offer.payload_types[0].number, 104);
  EXPECT_EQ(offer.payload_types[0].encoding, "AMR-WB/16000/1");
  EXPECT_EQ(offer.payload_types[1].number, 105);
  EXPECT_EQ(offer.bandwidth_kbps, 41U);
  EXPECT_TRUE(offer.preconditions->local_ready);
  EXPECT_FALSE(offer.preconditions->remote_ready);
  EXPECT_EQ(offer.preconditions->remote_strength, "mandatory");
  reply(update, "200 OK", "Require: precondition\r\n", peer_sdp(kAllResources));

  reply(invite_, "180 Ringing", dialog_headers());
  EXPECT_TRUE(happened("ringing"));
  EXPECT_TRUE(FakeMedia::paths().empty());  // RFC 3312, 6: no media before
  reply(invite_, "200 OK", dialog_headers());
  const Sent ack = expect("ACK");
  EXPECT_EQ(ack.message.cseq()->number, invite_.message.cseq()->number);
  EXPECT_EQ(ack.message.uri(), "sip:u2@10.46.0.11:5070");
  EXPECT_TRUE(contains(event("established").value_or(""),
                       R"("codec":"AMR-WB","bitrate":23850,"remote_address":"10.46.0.11",)"
                       R"("remote_port":50000,"local_port":49152)"));
  ASSERT_EQ(FakeMedia::paths().size(), 1U);
  const MediaPath& path = FakeMedia::paths()[0];
  EXPECT_EQ(path.address, "10.46.0.11");
  EXPECT_EQ(path.rtp_port, 50000);
  EXPECT_EQ(path.rtcp_port, 50001);
  EXPECT_EQ(path.codec.payload_type.number, 104);
  EXPECT_TRUE(path.send);
  reply(invite_, "200 OK", dialog_headers());  // the ACK was lost
  expect("ACK");
  EXPECT_FALSE(happened("established"));

  execute("hangup");
  const Sent bye = expect("BYE");
  EXPECT_EQ(bye.message.header_or("Reason", ""), R"(RELEASE_CAUSE;cause=1;text="User ends call")");
  EXPECT_FALSE(FakeMedia::paths().back().send);
  reply(bye, "200 OK");
  EXPECT_TRUE(contains(next_event(), R"("event":"media","call":1,"sent":5,"received":4)"));
  EXPECT_TRUE(contains(next_event(), R"("event":"ended","call":1,"by":"local")"));
  EXPECT_FALSE(client_->execute("hangup"));
}

TEST_F(CallerTest, WaitsForTheResourcesThatAScenarioReports) {
  config_.reserve = false;
  restart();
  reply(dial_until_prack(), "200 OK");
  network_.advance(seconds(10));
  expect_silence();
  execute("reserve");
  expect("UPDATE");
  EXPECT_FALSE(client_->execute("reserve"));
}

// The answer comes in a 183 without precondition: nothing to confirm (NG.114, 2.2.5).
TEST_F(CallerTest, TheCalledSideMayDoWithoutPreconditions) {
  execute("call sip:b@ims.test");
  invite_ = expect("INVITE");
  reply(invite_, "183 Session Progress", reliable(1, "b", false), peer_sdp(""));
  reply(expect("PRACK"), "200 OK");
  network_.advance(seconds(1));
  expect_silence();
  reply(invite_, "200 OK", dialog_headers());
  expect("ACK");
  EXPECT_TRUE(happened("established"));
}

// Only the called side sends reliable responses (RFC 3262, 3), and there is nothing to answer an
// offer to before our own has its answer (RFC 3311, 5.2).
TEST_F(CallerTest, RefusesPrackAndUpdateBeforeAnyAnswer) {
  execute("call sip:b@ims.test");
  invite_ = expect("INVITE");
  deliver_in_dialog("PRACK", 1, "RAck: 1 1 INVITE\r\n");
  expect("481");
  deliver_in_dialog("UPDATE", 2, "", peer_sdp(""));
  expect("491");
  reply(invite_, "183 Session Progress", reliable(1), peer_sdp(kNoResources));
  expect("PRACK");
  deliver_in_dialog("PRACK", 3, "RAck: 1 1 INVITE\r\n");
  expect("481");
}

// RFC 3262, 4.
TEST_F(CallerTest, AcknowledgesEachReliableResponseOnce) {
  dial_until_prack();
  reply(invite_, "183 Session Progress", reliable(20), peer_sdp(kNoResources));
  reply(invite_, "180 Ringing", reliable(22, "b", false));
  expect_silence();
  reply(invite_, "180 Ringing", reliable(21, "b", false));
  EXPECT_TRUE(contains(expect("PRACK").message.header_or("RAck", ""), "21 "));
}

// RFC 3261, 13.2.2.4: the 2xx sets the final route.
TEST_F(CallerTest, TheAcceptanceSetsTheRoute) {
  execute("call sip:b@ims.test preconditions=off");
  invite_ = expect("INVITE");
  reply(invite_, "180 Ringing", dialog_headers());
  reply(invite_, "200 OK",
        "To: <sip:b@ims.test>;tag=b\r\nContact: <sip:late@10.46.0.11>\r\n"
        "Record-Route: <sip:10.46.0.1:6100;lr>\r\n",
        peer_sdp(""));
  const Sent ack = expect("ACK");
  EXPECT_EQ(ack.message.headers("Route"), Lines{"<sip:10.46.0.1:6100;lr>"});
  EXPECT_EQ(ack.message.uri(), "sip:late@10.46.0.11");
}

// ims.md 3.2, "Kaynak hatası": the network ends the attempt with 488.
TEST_F(CallerTest, ReportsARejection) {
  dial_until_prack();
  reply(invite_, "488 Resources not available", "Reason: SIP;cause=488\r\n");
  EXPECT_EQ(expect("ACK").message.header_or("Via", ""), invite_.message.header_or("Via", "x"));
  EXPECT_TRUE(contains(event("ended").value_or(""),
                       R"("by":"remote","status":488,"reason":"SIP;cause=488")"));
}

TEST_F(CallerTest, CancelsAfterTheFirstResponse) {
  execute("call sip:b@ims.test");
  invite_ = expect("INVITE");
  execute("hangup");
  expect_silence();  // RFC 3261, 9.1
  reply(invite_, "100 Trying");
  const Sent cancel = expect("CANCEL");
  reply(cancel, "200 OK");
  reply(invite_, "487 Request Terminated");
  expect("ACK");
  EXPECT_TRUE(contains(event("ended").value_or(""), R"("by":"local","status":487)"));
}

// RFC 3261, 9.1: a called side that never sends the 487 does not keep the call alive.
TEST_F(CallerTest, ACancelledCallEndsWithoutAFinalResponse) {
  execute("call sip:b@ims.test");
  invite_ = expect("INVITE");
  reply(invite_, "180 Ringing", dialog_headers());
  execute("hangup");
  reply(expect("CANCEL"), "200 OK");
  events_.clear();
  network_.advance(seconds(127));
  EXPECT_TRUE(events_.empty());
  network_.advance(seconds(1));
  EXPECT_TRUE(contains(event("ended").value_or(""),
                       R"("by":"local","status":0,"reason":"no final response after CANCEL")"));
}

// The called side answers while the CANCEL is on its way.
TEST_F(CallerTest, EndsACallThatWasAnsweredTooLate) {
  execute("call sip:b@ims.test");
  invite_ = expect("INVITE");
  reply(invite_, "180 Ringing", dialog_headers());
  execute("hangup");
  expect("CANCEL");
  reply(invite_, "200 OK", dialog_headers(), peer_sdp(""));
  expect("ACK");
  reply(expect("BYE"), "200 OK");
  EXPECT_TRUE(event("ended"));
}

// RFC 3261, 13.2.2.4 and TS 24.229, 5.1.3.1: one of two devices answers, then the other one too.
TEST_F(CallerTest, KeepsTheFirstOfTwoAnswers) {
  dial_until_prack();
  reply(invite_, "183 Session Progress", reliable(7, "c"), peer_sdp(kNoResources));
  const Sent second = expect("PRACK");
  EXPECT_EQ(tag_of(second.message.header_or("To", "")), "c");
  reply(invite_, "200 OK", dialog_headers("c"));
  EXPECT_EQ(tag_of(expect("ACK").message.header_or("To", "")), "c");
  EXPECT_TRUE(happened("established"));
  reply(invite_, "200 OK", dialog_headers("b"));
  EXPECT_EQ(tag_of(expect("ACK").message.header_or("To", "")), "b");
  EXPECT_EQ(tag_of(expect("BYE").message.header_or("To", "")), "b");
  EXPECT_FALSE(happened("ended"));
}

TEST_F(CallerTest, EndsACallWithAnUnusableAnswer) {
  execute("call sip:b@ims.test preconditions=off");
  invite_ = expect("INVITE");
  EXPECT_FALSE(invite_.message.lists_token("Supported", "precondition"));
  EXPECT_FALSE(audio_of(invite_.message).preconditions);
  reply(invite_, "200 OK", dialog_headers(), peer_sdp("", "G722/8000/1"));
  expect("ACK");
  expect("BYE");
  EXPECT_TRUE(happened("answer_unusable"));
}

TEST_F(CallerTest, OffersVideoOnRequest) {
  execute("call sip:b@ims.test video");
  const auto sdp = parse_sdp(expect("INVITE").message.body());
  ASSERT_TRUE(sdp);
  ASSERT_EQ(sdp.value().after_audio.size(), 1U);
  EXPECT_EQ(sdp.value().after_audio[0].type, "video");
  EXPECT_NE(sdp.value().after_audio[0].port, 0);
}

// ims.md 3.3, "A bekletir": sendonly in the offer, recvonly in the answer.
TEST_F(CallerTest, HoldsAndResumes) {
  establish();
  execute("hold");
  const Sent hold = expect("INVITE");
  EXPECT_EQ(audio_of(hold.message).direction, Direction::sendonly);
  EXPECT_EQ(audio_of(hold.message).payload_types[0].number, 104);
  EXPECT_FALSE(client_->execute("resume"));  // one change at a time
  reply(hold, "200 OK", dialog_headers(), peer_sdp("a=recvonly\r\n"));
  EXPECT_EQ(expect("ACK").message.cseq()->number, hold.message.cseq()->number);
  reply(hold, "200 OK", dialog_headers(), peer_sdp("a=recvonly\r\n"));  // the ACK was lost
  expect("ACK");
  EXPECT_TRUE(contains(event("modified").value_or(""), R"("by":"local","direction":"sendonly")"));
  EXPECT_TRUE(FakeMedia::paths().back().send);

  execute("inactive");
  const Sent inactive = expect("INVITE");
  reply(inactive, "200 OK", dialog_headers(), peer_sdp("a=inactive\r\n"));
  expect("ACK");
  EXPECT_FALSE(FakeMedia::paths().back().send);

  execute("resume");
  const Sent resume = expect("INVITE");
  EXPECT_EQ(audio_of(resume.message).direction, Direction::sendrecv);
  reply(resume, "200 OK", dialog_headers(), peer_sdp("a=sendrecv\r\n"));
  expect("ACK");
  EXPECT_TRUE(FakeMedia::paths().back().send);
}

TEST_F(CallerTest, AFailedChangeLeavesTheCallAsItWas) {
  establish();
  execute("hold");
  reply(expect("INVITE"), "491 Request Pending");
  expect("ACK");
  EXPECT_TRUE(contains(event("modify_failed").value_or(""), R"("status":491)"));
  execute("hold");                                     // possible again
  reply(expect("INVITE"), "481 Call Does Not Exist");  // RFC 3261, 14.1: this one ends it
  expect("ACK");
  EXPECT_EQ(expect("BYE").message.header_or("Reason", ""),
            R"(RELEASE_CAUSE;cause=5;text="SIP response time-out")");
}

TEST_F(CallerTest, IsHeldByTheOtherSide) {
  establish();
  deliver_in_dialog("INVITE", 1, "Contact: <sip:new@10.46.0.11:5070>\r\n",
                    peer_sdp("a=sendonly\r\n"));
  const Sent answer = expect("200");
  EXPECT_EQ(audio_of(answer.message).direction, Direction::recvonly);
  EXPECT_TRUE(contains(event("modified").value_or(""), R"("by":"remote","direction":"recvonly")"));
  EXPECT_FALSE(FakeMedia::paths().back().send);
  EXPECT_FALSE(client_->execute("hold"));  // the ACK is missing
  network_.advance(seconds(2));
  expect("200");
  deliver_in_dialog("ACK", 1);
  network_.advance(seconds(60));
  expect_silence();
  execute("hangup");
  EXPECT_EQ(expect("BYE").message.uri(), "sip:new@10.46.0.11:5070");
}

TEST_F(CallerTest, RefusesAnOfferWhileItsOwnIsOpen) {
  establish();
  execute("hold");
  expect("INVITE");
  deliver_in_dialog("INVITE", 1, "", peer_sdp("a=sendonly\r\n"));
  expect("491");  // RFC 3261, 14.2
}

TEST_F(CallerTest, IsEndedByTheOtherSide) {
  establish();
  deliver_in_dialog("BYE", 1, "Reason: SIP;cause=503\r\n");
  expect("200");
  EXPECT_TRUE(contains(event("ended").value_or(""),
                       R"("by":"remote","status":0,"reason":"SIP;cause=503")"));
  deliver_in_dialog("BYE", 2);
  expect("481");
}

TEST_F(CallerTest, RefusesAnOldSequenceNumber) {
  establish();
  deliver_in_dialog("OPTIONS", 5);
  expect("200");
  deliver_in_dialog("OPTIONS", 4);
  expect("500");  // RFC 3261, 12.2.2
}

TEST_F(CallerTest, DeregistrationEndsTheCallFirst) {
  establish();
  execute("deregister");
  expect("BYE");
  expect("REGISTER");
}

TEST_F(CallerTest, AnUnansweredInviteTimesOut) {
  execute("call sip:b@ims.test");
  network_.advance(seconds(128));
  EXPECT_TRUE(contains(event("ended").value_or(""), R"("by":"timeout")"));
}

// ---------------------------------------------------------------------------------------------

class CalledTest : public CallTest {
 protected:
  void invite(const std::string& headers, const std::string& body) {
    deliver(fmt::format("INVITE sip:u1@10.46.0.10:5070 SIP/2.0\r\n"
                        "Via: SIP/2.0/UDP 10.46.0.1:6100;branch=z9hG4bKinv\r\n"
                        "Via: SIP/2.0/UDP 10.46.0.11:5070;branch=z9hG4bKother\r\n"
                        "Record-Route: <sip:10.46.0.1:6100;lr>\r\nRecord-Route: <sip:x;lr>\r\n"
                        "From: <sip:+447700900456@ims.test>;tag=a\r\n"
                        "To: <sip:+447700900123@ims.test>\r\nCall-ID: in1\r\nCSeq: 10 INVITE\r\n"
                        "Contact: <sip:u2@10.46.0.11:5070>\r\n{}Content-Length: {}\r\n\r\n{}",
                        headers, body.size(), body),
            protected_flow());
  }

  void request(std::string_view method, int cseq, std::string_view to_tag,
               const std::string& headers = "", const std::string& body = "") {
    deliver(fmt::format("{0} sip:u1@10.46.0.10:5070 SIP/2.0\r\n"
                        "Via: SIP/2.0/UDP 10.46.0.1:6100;branch=z9hG4bK{0}{1}\r\n"
                        "From: <sip:+447700900456@ims.test>;tag=a\r\n"
                        "To: <sip:+447700900123@ims.test>;tag={2}\r\nCall-ID: in1\r\n"
                        "CSeq: {1} {0}\r\n{3}Content-Length: {4}\r\n\r\n{5}",
                        method, cseq, to_tag, headers, body.size(), body),
            protected_flow());
  }

  void cancel() {
    deliver(
        "CANCEL sip:u1@10.46.0.10:5070 SIP/2.0\r\n"
        "Via: SIP/2.0/UDP 10.46.0.1:6100;branch=z9hG4bKinv\r\n"
        "From: <sip:+447700900456@ims.test>;tag=a\r\nTo: <sip:+447700900123@ims.test>\r\n"
        "Call-ID: in1\r\nCSeq: 10 CANCEL\r\nReason: SIP;cause=488\r\n\r\n",
        protected_flow());
  }

  // INVITE with everything up to the 183; returns it.
  Sent invite_until_progress() {
    invite("Supported: 100rel, precondition\r\n", peer_sdp(kNoResources));
    expect("100");
    return expect("183");
  }

  static std::string rack(const Sent& progress) {
    return fmt::format("RAck: {} 10 INVITE\r\n", progress.message.header_or("RSeq", ""));
  }
};

TEST_F(CalledTest, WholeCallWithPreconditions) {
  const Sent progress = invite_until_progress();
  const SipMessage& m = progress.message;
  EXPECT_TRUE(m.lists_token("Require", "100rel"));
  EXPECT_TRUE(m.lists_token("Require", "precondition"));
  EXPECT_EQ(m.headers("Via").size(), 2U);
  EXPECT_EQ(m.headers("Record-Route"), (Lines{"<sip:10.46.0.1:6100;lr>", "<sip:x;lr>"}));
  const std::string tag = tag_of(m.header_or("To", ""));
  EXPECT_FALSE(tag.empty());
  const AudioMedia answer = audio_of(m);
  ASSERT_EQ(answer.payload_types.size(), 2U);  // TS 24.229, 6.1.3: one codec
  EXPECT_EQ(answer.payload_types[0].number, 104);
  EXPECT_EQ(answer.bandwidth_kbps, 41U);
  ASSERT_TRUE(answer.preconditions);
  EXPECT_FALSE(answer.preconditions->local_ready);
  EXPECT_TRUE(answer.preconditions->confirm_remote);

  network_.advance(milliseconds(0));  // our resources
  request("PRACK", 11, tag, rack(progress));
  expect("200");
  expect_silence();  // the caller's resources are missing
  request(
      "UPDATE", 12, tag, "Require: precondition\r\n",
      peer_sdp("a=curr:qos local sendrecv\r\na=curr:qos remote none\r\n"
               "a=des:qos mandatory local sendrecv\r\na=des:qos mandatory remote sendrecv\r\n"));
  const Sent updated = expect("200");
  EXPECT_TRUE(updated.message.lists_token("Require", "precondition"));
  const AudioMedia status = audio_of(updated.message);
  EXPECT_TRUE(status.preconditions->local_ready);
  EXPECT_TRUE(status.preconditions->remote_ready);
  EXPECT_FALSE(status.preconditions->confirm_remote);
  const Sent ringing = expect("180");
  EXPECT_EQ(tag_of(ringing.message.header_or("To", "")), tag);
  EXPECT_TRUE(ringing.message.body().empty());

  network_.advance(config_.answer_delay);
  const Sent accepted = expect("200");
  EXPECT_EQ(accepted.message.cseq()->method, "INVITE");
  EXPECT_TRUE(accepted.message.body().empty());  // the answer was in the 183
  EXPECT_FALSE(happened("established"));
  request("ACK", 10, tag);
  EXPECT_TRUE(happened("established"));
  EXPECT_TRUE(FakeMedia::paths().back().send);

  execute("hangup");
  const Sent bye = expect("BYE");
  EXPECT_EQ(bye.message.uri(), "sip:u2@10.46.0.11:5070");
  EXPECT_EQ(bye.message.headers("Route"), (Lines{"<sip:10.46.0.1:6100;lr>", "<sip:x;lr>"}));
  EXPECT_TRUE(contains(bye.message.header_or("From", ""), tag));
}

// The caller is ready first; the user is alerted when our QoS flow comes.
TEST_F(CalledTest, DoesNotRingWithoutItsOwnResources) {
  config_.reserve = false;
  restart();
  const Sent progress = invite_until_progress();
  const std::string tag = tag_of(progress.message.header_or("To", ""));
  request("PRACK", 11, tag, rack(progress));
  expect("200");
  request("UPDATE", 12, tag, "Require: precondition\r\n", peer_sdp(kAllResources));
  EXPECT_FALSE(audio_of(expect("200").message).preconditions->local_ready);
  network_.advance(seconds(20));
  expect_silence();
  execute("reserve");
  expect("180");
}

// Without 100rel the answer can only come in the 200.
TEST_F(CalledTest, AnswersACallerWithoutReliableResponses) {
  config_.answer = false;
  restart();
  invite("", peer_sdp(""));
  expect("100");
  expect("180");
  network_.advance(seconds(20));
  expect_silence();
  execute("answer");
  const Sent accepted = expect("200");
  EXPECT_FALSE(audio_of(accepted.message).preconditions);
  request("ACK", 10, tag_of(accepted.message.header_or("To", "")));
  EXPECT_TRUE(happened("established"));
}

TEST_F(CalledTest, UsesReliableResponsesWithoutPreconditions) {
  invite("Supported: 100rel\r\n", peer_sdp(""));
  expect("100");
  const Sent progress = expect("183");
  EXPECT_FALSE(progress.message.lists_token("Require", "precondition"));
  EXPECT_FALSE(audio_of(progress.message).preconditions);
  network_.advance(milliseconds(0));
  request("PRACK", 11, tag_of(progress.message.header_or("To", "")), rack(progress));
  expect("200");
  expect("180");
}

// RFC 3262, 3: T1 doubling, and 5xx after 64 * T1.
TEST_F(CalledTest, RepeatsTheReliableResponseUntilItGivesUp) {
  config_.reserve = false;
  restart();
  invite_until_progress();
  for (const int64_t pause : {2, 4, 8, 16, 32}) {
    network_.advance(seconds(pause) - milliseconds(1));
    expect_silence();
    network_.advance(milliseconds(1));
    expect("183");
  }
  network_.advance(seconds(66));  // 62 + 66 = 128
  expect("183");
  expect("500");
  EXPECT_TRUE(contains(event("ended").value_or(""), "no PRACK"));
}

// RFC 3261, 13.3.1.4: the interval of the 2xx doubles up to T2.
TEST_F(CalledTest, RepeatsTheAcceptanceUntilItsAck) {
  invite("", peer_sdp(""));
  expect("100");
  expect("180");
  network_.advance(config_.answer_delay);
  const Sent accepted = expect("200");
  for (const int64_t pause : {2, 4, 8, 16, 16, 16}) {
    network_.advance(seconds(pause) - milliseconds(1));
    expect_silence();
    network_.advance(milliseconds(1));
    expect("200");
  }
  request("ACK", 10, tag_of(accepted.message.header_or("To", "")));
  network_.advance(seconds(100));
  expect_silence();
}

// RFC 3261, 13.2.2.4: the ACK has the number of the INVITE.
TEST_F(CalledTest, AnAckBelongsToItsInvite) {
  invite("", peer_sdp(""));
  expect("100");
  const std::string tag = tag_of(expect("180").message.header_or("To", ""));
  request("ACK", 10, tag);  // nothing is accepted yet
  EXPECT_TRUE(happened("ack_unmatched"));
  network_.advance(config_.answer_delay);
  expect("200");
  request("ACK", 999, tag);
  EXPECT_TRUE(contains(event("ack_unmatched").value_or(""), R"("cseq":999,"invite":10)"));
  request("ACK", 9, tag);  // late, from an earlier one
  EXPECT_TRUE(events_.empty());
  network_.advance(seconds(2));
  expect("200");
  request("ACK", 10, tag);
  EXPECT_TRUE(happened("established"));
  network_.advance(seconds(100));
  expect_silence();
}

// RFC 3261, 15.1.2: a BYE in the early dialog also ends the INVITE.
TEST_F(CalledTest, AnEarlyByeEndsTheInvite) {
  const Sent progress = invite_until_progress();
  request("BYE", 11, tag_of(progress.message.header_or("To", "")));
  EXPECT_EQ(expect("200").message.cseq()->method, "BYE");
  EXPECT_EQ(expect("487").message.cseq()->method, "INVITE");
  EXPECT_TRUE(happened("ended"));
}

// RFC 3262, 3: "The UAS MUST send any non-100 provisional response reliably if the initial request
// contained a Require header field with the option tag 100rel."
TEST_F(CalledTest, RingsReliablyIfTheCallerRequiresIt) {
  invite("Require: 100rel\r\n", peer_sdp(""));
  expect("100");
  const Sent progress = expect("183");
  const std::string tag = tag_of(progress.message.header_or("To", ""));
  network_.advance(milliseconds(0));
  request("PRACK", 11, tag, rack(progress));
  expect("200");
  const Sent ringing = expect("180");
  EXPECT_TRUE(ringing.message.lists_token("Require", "100rel"));
  EXPECT_EQ(parse_number<uint32_t>(ringing.message.header_or("RSeq", "")),
            *parse_number<uint32_t>(progress.message.header_or("RSeq", "")) + 1);
  EXPECT_TRUE(ringing.message.body().empty());
  request("PRACK", 12, tag, rack(progress));  // the one before
  expect("481");
  network_.advance(milliseconds(500));
  request("UPDATE", 13, tag, "", peer_sdp(""));  // no answer is open
  expect("200");
  network_.advance(milliseconds(500));  // the user answers before the PRACK (RFC 3262, 3)
  EXPECT_EQ(expect("200").message.cseq()->method, "INVITE");
  request("PRACK", 14, tag, rack(ringing));
  EXPECT_EQ(expect("200").message.cseq()->method, "PRACK");
  network_.advance(seconds(2));
  EXPECT_EQ(expect("200").message.cseq()->method, "INVITE");  // still without its ACK
  request("ACK", 10, tag);
  EXPECT_TRUE(happened("established"));
}

TEST_F(CalledTest, GivesUpARequiredReliableRinging) {
  config_.answer = false;
  restart();
  invite("Require: 100rel\r\n", peer_sdp(""));
  expect("100");
  const Sent progress = expect("183");
  network_.advance(milliseconds(0));
  request("PRACK", 11, tag_of(progress.message.header_or("To", "")), rack(progress));
  expect("200");
  expect("180");
  for (const int64_t pause : {2, 4, 8, 16, 32}) {  // without the limit of the 2xx
    network_.advance(seconds(pause));
    expect("180");
  }
  network_.advance(seconds(66));
  expect("180");
  expect("500");
  EXPECT_TRUE(contains(event("ended").value_or(""), "no PRACK"));
}

TEST_F(CalledTest, RefusesAWrongRack) {
  const Sent progress = invite_until_progress();
  const std::string tag = tag_of(progress.message.header_or("To", ""));
  request("PRACK", 11, tag, "RAck: 9999 10 INVITE\r\n");
  expect("481");
  request("PRACK", 12, tag, rack(progress));
  expect("200");
  request("PRACK", 13, tag, rack(progress));
  expect("481");
}

TEST_F(CalledTest, EndsACallWithoutAck) {
  invite("", peer_sdp(""));
  expect("100");
  expect("180");
  network_.advance(config_.answer_delay);
  expect("200");
  network_.advance(seconds(127));
  EXPECT_FALSE(client_->execute("hangup"));  // RFC 3261, 15: not before the ACK
  network_.sent.clear();
  network_.advance(seconds(1));
  EXPECT_EQ(network_.sent.back().message.header_or("Reason", ""),
            R"(RELEASE_CAUSE;cause=4;text="SIP timeout - no ACK")");
}

TEST_F(CalledTest, IsCancelled) {
  invite_until_progress();
  cancel();
  const Sent cancelled = expect("200");
  EXPECT_EQ(cancelled.message.cseq()->method, "CANCEL");
  const Sent terminated = expect("487");
  EXPECT_EQ(terminated.message.cseq()->method, "INVITE");
  EXPECT_EQ(cancelled.message.header_or("To", ""), terminated.message.header_or("To", "x"));  // 9.2
  EXPECT_TRUE(contains(event("ended").value_or(""), "SIP;cause=488"));
  cancel();  // a repeated CANCEL gets the same answer
  expect("200");
}

TEST_F(CalledTest, TheUserCanReject) {
  config_.answer = false;
  restart();
  invite("", peer_sdp(""));
  expect("100");
  expect("180");
  execute("reject 1 603");
  EXPECT_EQ(expect("603").message.reason(), "Decline");
  EXPECT_TRUE(happened("ended"));
}

// TS 24.229, 6.1.3.
TEST_F(CalledTest, RefusesAnOfferWithoutACommonCodec) {
  invite("Supported: 100rel\r\n", peer_sdp("", "G722/8000/1"));
  expect("100");
  const AudioMedia supported = audio_of(expect("488").message);
  EXPECT_EQ(supported.payload_types[0].encoding, "EVS/16000/1");
  EXPECT_TRUE(happened("ended"));
}

TEST_F(CalledTest, RefusesAnInviteWithoutAnOffer) {
  invite("Supported: 100rel\r\n", "");
  expect("100");
  expect("488");
}

TEST_F(CalledTest, DeclinesVideo) {
  invite("", peer_sdp("") + "m=video 50002 RTP/AVP 113\r\na=rtpmap:113 H264/90000\r\n");
  expect("100");
  expect("180");
  network_.advance(config_.answer_delay);
  const auto answer = parse_sdp(expect("200").message.body());
  ASSERT_TRUE(answer);
  ASSERT_EQ(answer.value().after_audio.size(), 1U);
  EXPECT_EQ(answer.value().after_audio[0].port, 0);
  EXPECT_EQ(answer.value().after_audio[0].formats, "113");
}

// ims.md 2.3: a sec-agree that the P-CSCF did not remove makes the phone refuse PRACK and UPDATE.
TEST_F(CalledTest, RefusesUnknownExtensions) {
  const Sent progress = invite_until_progress();
  request("PRACK", 11, tag_of(progress.message.header_or("To", "")),
          rack(progress) + "Require: sec-agree\r\n");
  const Sent refusal = expect("420");
  EXPECT_EQ(refusal.message.header_or("Unsupported", ""), "sec-agree");
  EXPECT_TRUE(happened("request_refused"));
}

TEST_F(CalledTest, RefusesRequiredPreconditionsIfTheyAreDisabled) {
  config_.preconditions = false;
  restart();
  invite("Require: precondition\r\nSupported: 100rel\r\n", peer_sdp(kNoResources));
  expect("100");
  EXPECT_EQ(expect("420").message.header_or("Unsupported", ""), "precondition");
}

// RFC 3312, 11: whoever uses preconditions must support 100rel. If they are required, 421 names
// what is missing (RFC 3261, 21.4.15); if not, the call goes on without them.
TEST_F(CalledTest, PreconditionsNeedReliableResponses) {
  invite("Require: precondition\r\n", peer_sdp(kNoResources));
  expect("100");
  const Sent refusal = expect("421");
  EXPECT_TRUE(refusal.message.lists_token("Require", "100rel"));
  EXPECT_TRUE(contains(event("ended").value_or(""), R"("status":421)"));

  restart();
  invite("Supported: precondition\r\n", peer_sdp(kNoResources));
  expect("100");
  expect("180");
  EXPECT_TRUE(happened("precondition_without_100rel"));
  network_.advance(config_.answer_delay);
  EXPECT_FALSE(audio_of(expect("200").message).preconditions);
}

TEST_F(CalledTest, IgnoresSupportedPreconditionsIfTheyAreDisabled) {
  config_.preconditions = false;
  restart();
  invite("Supported: 100rel, precondition\r\n", peer_sdp(kNoResources));
  expect("100");
  const Sent progress = expect("183");
  EXPECT_FALSE(progress.message.lists_token("Require", "precondition"));
  EXPECT_FALSE(audio_of(progress.message).preconditions);
}

TEST_F(CalledTest, AnswersRequestsOutsideOfACall) {
  request("OPTIONS", 1, "nobody");
  expect("481");
  deliver(
      "INFO sip:a SIP/2.0\r\nVia: SIP/2.0/UDP 10.46.0.1:6100;branch=z9hG4bK9\r\n"
      "From: <sip:b>;tag=1\r\nTo: <sip:a>\r\nCall-ID: i\r\nCSeq: 1 INFO\r\n\r\n",
      protected_flow());
  EXPECT_TRUE(expect("405").message.lists_token("Allow", "PRACK"));
}

// ims.md 3.2, "Aranan numara".
TEST(DialUri, WritesTheNumberAsItWasDialled) {
  EXPECT_EQ(dial_uri("07700900123", "d"), "sip:07700900123;phone-context=d@d;user=phone");
  EXPECT_EQ(dial_uri("+447700900123", "d"), "sip:+447700900123@d;user=phone");
  EXPECT_EQ(dial_uri("tel:+447700900123", "d"), "tel:+447700900123");
  EXPECT_EQ(dial_uri("sip:x@y", "d"), "sip:x@y");
}

TEST_F(CallTest, RefusesBadCommands) {
  for (const char* bad :
       {"dial", "call", "call x y", "register x", "register fault=x", "register expires=-1",
        "sqn 1", "hangup", "hangup 7", "reject 1 200", "media 1 2", "deregister initial"}) {
    EXPECT_FALSE(client_->execute(bad)) << bad;
  }
  EXPECT_TRUE(client_->execute(""));
  EXPECT_TRUE(client_->execute("sqn ff9bb4d0b607"));
  expect_silence();
}

}  // namespace
}  // namespace gstack::ims_client
