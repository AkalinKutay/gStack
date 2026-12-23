#include "tests/ims/fake_diameter/control.h"
#include "tests/ims/fake_diameter/node_fixture.h"

namespace gstack::fake_diameter {
namespace {

constexpr std::string_view kSession = "pcscf.ims.test;7;1";

// The AAR of the calling UE, 10.46.0.10, for the call in docs/ims.md 3.3, with the AVPs that
// Kamailio puts into it (docs/ims.md 6.5).
constexpr std::string_view kAar =
    "01 0003ec c0 000109 01000014 00000091 00000092"
    "00000107 40 00001a 'pcscf.ims.test;7;1' 0000"
    "00000108 40 000016 'pcscf.ims.test' 0000"
    "00000128 40 000010 'ims.test'"
    "00000102 40 00000c 01000014"
    "00000104 40 000020 0000010a 40 00000c 000028af 00000102 40 00000c 01000014"
    "0000011b 40 000010 'ims.test'"
    "000001f8 c0 000018 000028af 'IMS Services'"
    "00000123 40 00000c 00015180"
    "000001bb 40 000038"
    "  000001c2 40 00000c 00000002"
    "  000001bc 40 000022 'sip:+447700900123@ims.test' 0000"
    "000001ca 80 000010 000032db 00000000"
    "00000205 c0 000258 000028af"
    "  00000206 c0 000010 000028af 00000001"
    "  00000207 c0 00013c 000028af"
    "    000001fd c0 000010 000028af 00000001"
    "    000001fb c0 000043 000028af 'permit out 17 from 10.46.0.11 50000 to 10.46.0.10 49152' 00"
    "    000001fb c0 000042 000028af 'permit in 17 from 10.46.0.10 49152 to 10.46.0.11 50000' 0000"
    "    000001fb c0 000043 000028af 'permit out 17 from 10.46.0.11 50001 to 10.46.0.10 49153' 00"
    "    000001fb c0 000042 000028af 'permit in 17 from 10.46.0.10 49153 to 10.46.0.11 50001' 0000"
    "    00000200 c0 000010 000028af 00000000"
    "  00000208 c0 000010 000028af 00000000"
    "  00000204 c0 000010 000028af 0000a410"
    "  00000217 80 000010 000028af 0000a410"
    "  00000203 c0 000010 000028af 0000a028"
    "  00000216 80 000010 000028af 0000a028"
    "  0000020a c0 000010 000028af 00000258"
    "  00000209 c0 000010 000028af 000007d0"
    "  0000020c c0 00003d 000028af 'uplink' 0a 'offer' 0a"
    "    'm=audio 49152 RTP/AVP 96' 0d0a 'b=AS:42' 0d0a 00 000000"
    "  0000020c c0 000040 000028af 'downlink' 0a 'answer' 0a"
    "    'm=audio 50000 RTP/AVP 96' 0d0a 'b=AS:41' 0d0a 00"
    "  000001ff c0 000010 000028af 00000002"
    "00000008 40 00000c 0a2e000a"
    "00000201 c0 000010 000028af 00000001"
    "00000201 c0 000010 000028af 00000002"
    "00000201 c0 000010 000028af 00000003"
    "00000201 c0 000010 000028af 00000004"
    "00000201 c0 000010 000028af 00000005"
    "00000201 c0 000010 000028af 00000006"
    "00000201 c0 000010 000028af 0000000c"
    "00000114 40 00000c 00000000"
    "0000001b 40 00000c 00015180";

CscfRequests::MediaComponent call_media() {
  CscfRequests::MediaComponent media;
  media.flow_descriptions = {"permit out 17 from 10.46.0.11 50000 to 10.46.0.10 49152",
                             "permit in 17 from 10.46.0.10 49152 to 10.46.0.11 50000",
                             "permit out 17 from 10.46.0.11 50001 to 10.46.0.10 49153",
                             "permit in 17 from 10.46.0.10 49153 to 10.46.0.11 50001"};
  media.codec_data = {"uplink\noffer\nm=audio 49152 RTP/AVP 96\r\nb=AS:42\r\n",
                      "downlink\nanswer\nm=audio 50000 RTP/AVP 96\r\nb=AS:41\r\n"};
  media.max_bandwidth_ul = 42000;
  media.max_bandwidth_dl = 41000;
  media.rs_bandwidth = 600;
  media.rr_bandwidth = 2000;
  return media;
}

class Rx : public NodeTest {
 protected:
  Rx() { connect_all(); }

  Message aar(std::string_view session, std::string_view framed_ip = "10.46.0.10") {
    return reply(kPcscf, pcscf_.aa(session, kSipImpu, framed_ip, call_media()));
  }
};

TEST_F(Rx, AuthorizesTheMediaOfACall) {
  EXPECT_EQ(to_hex(reply(kPcscf, wire(kAar))),
            to_hex(wire("01 000070 40 000109 01000014 00000091 00000092"
                        "00000107 40 00001a 'pcscf.ims.test;7;1' 0000"
                        "00000102 40 00000c 01000014"
                        "00000108 40 000015 'core.ims.test' 000000"
                        "00000128 40 000010 'ims.test'"
                        "0000010c 40 00000c 000007d1")));
  ASSERT_EQ(node_.pcf().sessions().size(), 1U);
  EXPECT_EQ(node_.pcf().sessions().begin()->first, kSession);
  EXPECT_EQ(node_.pcf().sessions().begin()->second.framed_ip, "10.46.0.10");
}

TEST_F(Rx, RequestsOfTheCscfAreTheSameAar) {
  Message request = pcscf_.aa(kSession, kSipImpu, "10.46.0.10", call_media());
  request.hop_by_hop = 0x91;
  request.end_to_end = 0x92;
  EXPECT_EQ(to_hex(encode(request)), to_hex(wire(kAar)));
}

TEST_F(Rx, LogsTheServiceInformation) {
  events_.clear();
  reply(kPcscf, wire(kAar));
  const std::string& line = events_.at(0);
  for (
      const std::string_view part :
      {R"({"name":"Framed-IP-Address","flags":"M","value":"10.46.0.10"})",
       R"({"name":"Media-Component-Description","flags":"VM","value":[{"name":"Media-Component-Number")",
       R"({"name":"Flow-Description","flags":"VM","value":"permit in 17 from 10.46.0.10 49153 to 10.46.0.11 50001"})",
       R"({"name":"Codec-Data","flags":"VM","value":"uplink\u000aoffer\u000am=audio 49152 RTP/AVP 96\u000d\u000a)"}) {
    EXPECT_NE(line.find(part), std::string::npos) << part;
  }
}

TEST_F(Rx, UpdatesAKnownSession) {
  aar("a");
  aar("b", "10.46.0.11");
  EXPECT_EQ(result_code(aar("a")), 2001U);
  EXPECT_EQ(run_command(node_, "sessions"),
            R"({"ok":true,"sessions":[{"id":"a","framed_ip":"10.46.0.10"},)"
            R"({"id":"b","framed_ip":"10.46.0.11"}]})");
}

// TS 29.214 V17.6.0 4.4.2: the session is bound already.
TEST_F(Rx, AnUpdateNeedsNoAddress) {
  aar("a");
  Message update = pcscf_.aa("a", kSipImpu, "10.46.0.10", call_media());
  AvpList without;
  for (const Avp& avp : update.avps) {
    if (!avp.is(avp::kFramedIpAddress)) without.add(avp);
  }
  update.avps = without;
  EXPECT_EQ(result_code(reply(kPcscf, update)), 2001U);
  EXPECT_EQ(node_.pcf().sessions().at("a").framed_ip, "10.46.0.10");
}

TEST_F(Rx, NeedsTheAddressOfTheUe) {
  Message request = pcscf_.aa(kSession, kSipImpu, "10.46.0.10", call_media());
  AvpList without;
  for (const Avp& avp : request.avps) {
    if (!avp.is(avp::kFramedIpAddress)) without.add(avp);
  }
  request.avps = without;
  EXPECT_EQ(result_code(reply(kPcscf, request)), 5005U);
  EXPECT_TRUE(node_.pcf().sessions().empty());
}

// TS 29.214 V17.6.0 5.5.1; docs/ims.md 6.5
TEST_F(Rx, RefusesOnRequest) {
  EXPECT_EQ(run_command(node_, "answer AAR experimental 5063"), R"({"ok":true})");
  EXPECT_EQ(to_hex(reply(kPcscf, wire(kAar))),
            to_hex(wire("01 000084 40 000109 01000014 00000091 00000092"
                        "00000107 40 00001a 'pcscf.ims.test;7;1' 0000"
                        "00000102 40 00000c 01000014"
                        "00000108 40 000015 'core.ims.test' 000000"
                        "00000128 40 000010 'ims.test'"
                        "00000129 40 000020 0000010a 40 00000c 000028af"
                        "                   0000012a 40 00000c 000013c7")));
  EXPECT_TRUE(node_.pcf().sessions().empty());
  for (const uint32_t code : {5061U, 5065U}) {
    run_command(node_, "answer AAR experimental " + std::to_string(code));
    EXPECT_EQ(experimental_result(aar(kSession)), code);
  }
  run_command(node_, "answer AAR normal");
  EXPECT_EQ(result_code(aar(kSession)), 2001U);
}

constexpr std::string_view kStr =
    "01 0000b8 c0 000113 01000014 000000a1 000000a2"
    "00000107 40 00001a 'pcscf.ims.test;7;1' 0000"
    "00000108 40 000016 'pcscf.ims.test' 0000"
    "00000128 40 000010 'ims.test'"
    "00000102 40 00000c 01000014"
    "00000104 40 000020 0000010a 40 00000c 000028af 00000102 40 00000c 01000014"
    "0000011b 40 000010 'ims.test'"
    "000001f8 c0 000018 000028af 'IMS Services'"
    "00000127 40 00000c 00000001";

TEST_F(Rx, TerminatesASession) {
  aar(kSession);
  EXPECT_EQ(to_hex(reply(kPcscf, wire(kStr))),
            to_hex(wire("01 000064 40 000113 01000014 000000a1 000000a2"
                        "00000107 40 00001a 'pcscf.ims.test;7;1' 0000"
                        "00000108 40 000015 'core.ims.test' 000000"
                        "00000128 40 000010 'ims.test'"
                        "0000010c 40 00000c 000007d1")));
  EXPECT_TRUE(node_.pcf().sessions().empty());
  EXPECT_EQ(result_code(decode(reply(kPcscf, wire(kStr))).value()), 5002U);  // unknown now
}

TEST_F(Rx, RequestsOfTheCscfAreTheSameStr) {
  Message request = pcscf_.session_termination(kSession, 1);
  request.hop_by_hop = 0xa1;
  request.end_to_end = 0xa2;
  EXPECT_EQ(to_hex(encode(request)), to_hex(wire(kStr)));
}

// TS 29.214 V17.6.0 5.6.7; the session stays until STR.
TEST_F(Rx, AbortsASession) {
  aar(kSession);
  EXPECT_EQ(run_command(node_, "asr pcscf.ims.test;7;1 2"), R"({"ok":true})");
  EXPECT_EQ(to_hex(last_sent(kPcscf)), to_hex(wire("01 00009c c0 000112 01000014 00000001 00000001"
                                                   "00000107 40 00001a 'pcscf.ims.test;7;1' 0000"
                                                   "00000108 40 000015 'core.ims.test' 000000"
                                                   "00000128 40 000010 'ims.test'"
                                                   "0000011b 40 000010 'ims.test'"
                                                   "00000125 40 000016 'pcscf.ims.test' 0000"
                                                   "00000102 40 00000c 01000014"
                                                   "000001f4 c0 000010 000028af 00000002")));
  EXPECT_EQ(node_.pcf().sessions().size(), 1U);

  // ASA, then STR with Termination-Cause DIAMETER_ADMINISTRATIVE (4)
  const Message request = decode(last_sent(kPcscf)).value();
  events_.clear();
  node_.on_message(kPcscf, encode(pcscf_.answer(request, result::kSuccess)), now_);
  ASSERT_EQ(events_.size(), 1U);
  EXPECT_NE(events_[0].find(R"("command":"ASA")"), std::string::npos);
  EXPECT_EQ(result_code(reply(kPcscf, pcscf_.session_termination(kSession, 4))), 2001U);
  EXPECT_TRUE(node_.pcf().sessions().empty());
}

// docs/ims.md 2.6: sessions outlive the connection and are aborted on the next one.
TEST_F(Rx, AbortsAfterTheConnectionIsBack) {
  aar(kSession);
  node_.on_disconnect(kPcscf, "test");
  EXPECT_FALSE(node_.abort_session(kSession, 0));
  constexpr LinkId kAgain = 9;
  connect(kAgain, pcscf_);
  EXPECT_TRUE(node_.abort_session(kSession, 0));
  const Message request = decode(last_sent(kAgain)).value();
  EXPECT_EQ(request.avps.text(avp::kSessionId), kSession);
  EXPECT_EQ(request.avps.u32(avp::kAbortCause), 0U);
}

TEST_F(Rx, AbortsASessionItDoesNotKnow) {
  EXPECT_TRUE(node_.abort_session("pcscf.ims.test;1;1", 0));
  EXPECT_EQ(decode(last_sent(kPcscf)).value().avps.text(avp::kDestinationHost), "pcscf.ims.test");
}

}  // namespace
}  // namespace gstack::fake_diameter
