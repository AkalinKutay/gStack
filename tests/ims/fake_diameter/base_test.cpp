#include "tests/ims/fake_diameter/control.h"
#include "tests/ims/fake_diameter/node_fixture.h"

namespace gstack::fake_diameter {
namespace {

using BaseProtocol = NodeTest;

// CER as Kamailio sends it; CEA with the AVPs of docs/ims.md 6.5.
constexpr std::string_view kCer =
    "01 000098 80 000101 00000000 00000011 00000022"
    "00000108 40 000016 'pcscf.ims.test' 0000"
    "00000128 40 000010 'ims.test'"
    "00000101 40 00000e 0001 7f000001 0000"
    "0000010a 40 00000c 000028af"
    "0000010d 00 000012 'gstack-ims' 0000"
    "00000104 40 000020 0000010a 40 00000c 000028af 00000102 40 00000c 01000014"
    "00000109 40 00000c 000028af";

TEST_F(BaseProtocol, AnswersTheCapabilitiesExchange) {
  node_.on_connect(kPcscf, now_);
  EXPECT_EQ(to_hex(reply(kPcscf, wire(kCer))),
            to_hex(wire("01 0000b8 00 000101 00000000 00000011 00000022"
                        "0000010c 40 00000c 000007d1"
                        "00000108 40 000015 'core.ims.test' 000000"
                        "00000128 40 000010 'ims.test'"
                        "00000101 40 00000e 0001 7f000001 0000"
                        "0000010a 40 00000c 000028af"
                        "0000010d 00 00001c 'gstack-fake-diameter'"
                        "00000109 40 00000c 000028af"
                        "00000109 40 00000c 000032db"
                        "00000104 40 000020 0000010a 40 00000c 000028af"
                        "                   00000102 40 00000c 01000014")));
  EXPECT_EQ(node_.open_peers(), std::vector<std::string>{"pcscf.ims.test"});
  EXPECT_TRUE(closed_.empty());
  EXPECT_NE(events_.at(0).find(R"("event":"received","peer":"pcscf.ims.test","command":"CER")"),
            std::string::npos);
  EXPECT_NE(events_.back().find(R"("event":"link_up","peer":"pcscf.ims.test")"), std::string::npos);
}

TEST_F(BaseProtocol, RequestsOfTheCscfStartWithTheSameCer) {
  Message cer = pcscf_.capabilities_exchange();
  cer.hop_by_hop = 0x11;
  cer.end_to_end = 0x22;
  EXPECT_EQ(to_hex(encode(cer)), to_hex(wire(kCer)));
}

// RFC 6733 7.1.3 and 7.2: 3010 is a protocol error, so the E bit is set.
TEST_F(BaseProtocol, RefusesAnUnknownPeer) {
  CscfRequests stranger("other.ims.test", "ims.test", kRxApplication);
  node_.on_connect(kPcscf, now_);
  EXPECT_EQ(to_hex(reply(kPcscf, encode(stranger.capabilities_exchange()))),
            to_hex(wire("01 000048 20 000101 00000000 00000001 00000001"
                        "00000108 40 000015 'core.ims.test' 000000"
                        "00000128 40 000010 'ims.test'"
                        "0000010c 40 00000c 00000bc2")));
  EXPECT_EQ(closed_, std::vector<LinkId>{kPcscf});

  CscfRequests other_realm("icscf.ims.test", "other.test", kCxApplication);
  node_.on_connect(kIcscf, now_);
  EXPECT_EQ(result_code(reply(kIcscf, other_realm.capabilities_exchange())), 3010U);
  EXPECT_EQ(closed_, (std::vector<LinkId>{kPcscf, kIcscf}));
}

TEST_F(BaseProtocol, RefusesAPeerWithTheWrongApplication) {
  CscfRequests wrong("pcscf.ims.test", "ims.test", kCxApplication);
  node_.on_connect(kPcscf, now_);
  const Message answer = reply(kPcscf, wrong.capabilities_exchange());
  EXPECT_EQ(result_code(answer), 5010U);
  EXPECT_EQ(answer.flags & kFlagError, 0);  // no protocol error
  EXPECT_EQ(closed_, std::vector<LinkId>{kPcscf});
  EXPECT_TRUE(node_.open_peers().empty());
}

TEST_F(BaseProtocol, ClosesOnARequestBeforeTheCapabilitiesExchange) {
  node_.on_connect(kIcscf, now_);
  node_.on_message(kIcscf, encode(icscf_.location_info(kTelImpu)), now_);
  EXPECT_TRUE(sent_[kIcscf].empty());
  EXPECT_EQ(closed_, std::vector<LinkId>{kIcscf});
}

TEST_F(BaseProtocol, AnswersTheWatchdog) {
  connect(kPcscf, pcscf_);
  EXPECT_EQ(to_hex(reply(kPcscf, wire("01 00003c 80 000118 00000000 00000031 00000032"
                                      "00000108 40 000016 'pcscf.ims.test' 0000"
                                      "00000128 40 000010 'ims.test'"))),
            to_hex(wire("01 000048 00 000118 00000000 00000031 00000032"
                        "0000010c 40 00000c 000007d1"
                        "00000108 40 000015 'core.ims.test' 000000"
                        "00000128 40 000010 'ims.test'")));
}

TEST_F(BaseProtocol, ClosesASilentConnection) {
  connect_all();
  now_ += std::chrono::seconds(10);
  reply(kPcscf, pcscf_.device_watchdog());
  now_ += std::chrono::milliseconds(4999);
  node_.on_tick(now_);
  EXPECT_TRUE(closed_.empty());
  now_ += std::chrono::milliseconds(1);
  node_.on_tick(now_);
  EXPECT_EQ(closed_, (std::vector<LinkId>{kIcscf, kScscf}));
  EXPECT_EQ(node_.open_peers(), std::vector<std::string>{"pcscf.ims.test"});
}

TEST_F(BaseProtocol, AnswersDisconnectPeerAndCloses) {
  connect(kPcscf, pcscf_);
  const Message answer = reply(kPcscf, pcscf_.disconnect_peer());
  EXPECT_TRUE(answer.is(Command::disconnect_peer));
  EXPECT_EQ(result_code(answer), 2001U);
  EXPECT_EQ(closed_, std::vector<LinkId>{kPcscf});
}

TEST_F(BaseProtocol, SendsDisconnectPeerAndClosesWithTheAnswer) {
  connect(kPcscf, pcscf_);
  ASSERT_TRUE(node_.disconnect("pcscf.ims.test", 0));
  EXPECT_EQ(to_hex(last_sent(kPcscf)), to_hex(wire("01 000048 80 00011a 00000000 00000001 00000001"
                                                   "00000108 40 000015 'core.ims.test' 000000"
                                                   "00000128 40 000010 'ims.test'"
                                                   "00000111 40 00000c 00000000")));
  EXPECT_TRUE(closed_.empty());
  const Message request = decode(last_sent(kPcscf)).value();
  node_.on_message(kPcscf, encode(pcscf_.answer(request, result::kSuccess)), now_);
  EXPECT_EQ(closed_, std::vector<LinkId>{kPcscf});
}

// RFC 6733 7.1.3; the header flags are E and the P bit of the request.
TEST_F(BaseProtocol, RefusesUnknownCommandsAndApplications) {
  connect_all();
  EXPECT_EQ(to_hex(reply(kScscf, wire("01 000030 c0 000131 01000000 00000041 00000042"
                                      "00000107 40 00001a 'scscf.ims.test;7;9' 0000"))),
            to_hex(wire("01 000064 60 000131 01000000 00000041 00000042"
                        "00000107 40 00001a 'scscf.ims.test;7;9' 0000"
                        "00000108 40 000015 'core.ims.test' 000000"
                        "00000128 40 000010 'ims.test'"
                        "0000010c 40 00000c 00000bb9")));

  Message wrong_header = icscf_.location_info(kTelImpu);
  wrong_header.application = kRxApplication;
  EXPECT_EQ(result_code(reply(kIcscf, wrong_header)), 3007U);
  // Cx on the connection of the P-CSCF
  CscfRequests cx_of_pcscf("pcscf.ims.test", "ims.test", kCxApplication);
  EXPECT_EQ(result_code(reply(kPcscf, cx_of_pcscf.location_info(kTelImpu))), 3007U);
}

TEST_F(BaseProtocol, ReportsAMissingSessionId) {
  connect_all();
  Message request = icscf_.location_info(kTelImpu);
  AvpList without;
  for (const Avp& avp : request.avps) {
    if (!avp.is(avp::kSessionId)) without.add(avp);
  }
  request.avps = without;
  const Message answer = reply(kIcscf, request);
  EXPECT_EQ(result_code(answer), 5005U);
  const auto failed = answer.avps.group(avp::kFailedAvp);
  ASSERT_TRUE(failed);
  EXPECT_NE(failed->find(avp::kSessionId), nullptr);
}

TEST_F(BaseProtocol, ClosesOnAnInvalidAvpLength) {
  connect(kPcscf, pcscf_);
  Bytes request = encode(pcscf_.device_watchdog());
  request[kHeaderBytes + 7] = 0xFF;
  sent_.clear();
  node_.on_message(kPcscf, request, now_);
  EXPECT_TRUE(sent_[kPcscf].empty());
  EXPECT_EQ(closed_, std::vector<LinkId>{kPcscf});
}

TEST_F(BaseProtocol, ReplacesTheConnectionOfARestartedPeer) {
  connect(kPcscf, pcscf_);
  constexpr LinkId kAgain = 9;
  connect(kAgain, pcscf_);
  EXPECT_EQ(closed_, std::vector<LinkId>{kPcscf});
  EXPECT_EQ(node_.open_peers(), std::vector<std::string>{"pcscf.ims.test"});
  ASSERT_TRUE(node_.abort_session("s", 0));
  EXPECT_TRUE(decode(last_sent(kAgain)).value().is(Command::abort_session));
}

TEST_F(BaseProtocol, DiscardsAnAnswerNobodyWaitsFor) {
  connect(kPcscf, pcscf_);
  ASSERT_TRUE(node_.abort_session("s", 0));
  Message answer = pcscf_.answer(decode(last_sent(kPcscf)).value(), result::kSuccess);
  answer.hop_by_hop += 1;
  sent_.clear();
  events_.clear();
  node_.on_message(kPcscf, encode(answer), now_);
  EXPECT_TRUE(sent_[kPcscf].empty());
  EXPECT_NE(events_.back().find("unexpected_answer"), std::string::npos);
}

TEST_F(BaseProtocol, CountsAnAnswerOnlyOnceAndOnlyForItsCommand) {
  connect(kPcscf, pcscf_);
  ASSERT_TRUE(node_.abort_session("s", 0));
  const Message answer = pcscf_.answer(decode(last_sent(kPcscf)).value(), result::kSuccess);
  Message other = answer;
  other.command = static_cast<uint32_t>(Command::session_termination);

  const auto unexpected = [this](const Message& message) {
    events_.clear();
    node_.on_message(kPcscf, encode(message), now_);
    return events_.back().find("unexpected_answer") != std::string::npos;
  };
  EXPECT_TRUE(unexpected(other));  // an STA with the Hop-by-Hop Identifier of the ASR
  EXPECT_FALSE(unexpected(answer));
  EXPECT_TRUE(unexpected(answer));  // nothing waits for it any more
}

// RFC 6733 3 and 6.2: an answer has the P bit of the request, never its T bit.
TEST_F(BaseProtocol, AnswersWithoutTheRetransmissionBit) {
  connect_all();
  constexpr uint8_t kRetransmitted = 0x10;
  Message request = icscf_.location_info(kTelImpu);
  request.flags = kFlagRequest | kFlagProxiable | kRetransmitted;
  EXPECT_EQ(reply(kIcscf, request).flags, kFlagProxiable);
  request = pcscf_.device_watchdog();
  request.flags = kFlagRequest | kRetransmitted;
  EXPECT_EQ(reply(kPcscf, request).flags, 0);
}

TEST_F(BaseProtocol, LogsMessagesAsJson) {
  connect_all();
  events_.clear();
  reply(kIcscf, icscf_.location_info(kTelImpu));
  ASSERT_EQ(events_.size(), 2U);
  const std::string line = events_[0].substr(events_[0].find("\"event\""));
  EXPECT_EQ(line, R"("event":"received","peer":"icscf.ims.test","command":"LIR","flags":"RP",)"
                  R"("application":16777216,"hop_by_hop":8,)"
                  R"("avps":[{"name":"Session-Id","flags":"M","value":"icscf.ims.test;7;1"},)"
                  R"({"name":"Origin-Host","flags":"M","value":"icscf.ims.test"},)"
                  R"({"name":"Origin-Realm","flags":"M","value":"ims.test"},)"
                  R"({"name":"Destination-Realm","flags":"M","value":"ims.test"},)"
                  R"({"name":"Vendor-Specific-Application-Id","flags":"M","value":[)"
                  R"({"name":"Vendor-Id","flags":"M","value":10415},)"
                  R"({"name":"Auth-Application-Id","flags":"M","value":16777216}]},)"
                  R"({"name":"Auth-Session-State","flags":"M","value":1},)"
                  R"({"name":"Public-Identity","flags":"VM","value":"tel:+447700900123"}]})");
  EXPECT_NE(events_[1].find(R"("event":"sent","peer":"icscf.ims.test","command":"LIA")"),
            std::string::npos);
}

TEST(EventLog, EscapesTextAndShowsUnknownAvpsInHex) {
  AvpList avps;
  avps.add(avp::kCodecData, std::string_view("a\"\\\n\0", 5));
  avps.add(Avp{459, kAvpFlagVendor, 13019, {0, 0, 0, 7}});
  avps.add(avp::kFramedIpAddress, Bytes{10, 46, 0, 10});
  avps.add(avp::kHostIpAddress, Bytes{0, 1, 127, 0, 0, 1});
  avps.add(avp::kSipAuthenticate, Bytes{0xAB, 0xCD});
  avps.add(avp::kResultCode, Bytes{1});                                // wrong length
  avps.add(Avp{avp::kPublicIdentity.code, 0xA0, kVendor3gpp, {'x'}});  // P instead of M
  EXPECT_EQ(to_json(avps), R"([{"name":"Codec-Data","flags":"VM","value":"a\"\\\u000a\u0000"},)"
                           R"({"code":459,"vendor":13019,"flags":"V","value":"00000007"},)"
                           R"({"name":"Framed-IP-Address","flags":"M","value":"10.46.0.10"},)"
                           R"({"name":"Host-IP-Address","flags":"M","value":"127.0.0.1"},)"
                           R"({"name":"SIP-Authenticate","flags":"VM","value":"abcd"},)"
                           R"({"name":"Result-Code","flags":"M","value":"01"},)"
                           R"({"name":"Public-Identity","flags":"VP","value":"x"}])");
}

// size octets that are nothing but the headers of nested Failed-AVPs.
Bytes nested_groups(size_t size) {
  Bytes out;
  for (size_t left = size; left > 0; left -= 8) {
    const Bytes header = wire("00000117 40");
    out.insert(out.end(), header.begin(), header.end());
    for (const unsigned shift : {16U, 8U, 0U}) {
      out.push_back(static_cast<uint8_t>((left >> shift) & 0xFFU));
    }
  }
  return out;
}

TEST_F(BaseProtocol, SurvivesNestedGroups) {
  Message message = pcscf_.capabilities_exchange();
  const size_t room = (kMaxMessageBytes - encode(message).size()) / 8 * 8;
  message.avps.append(decode_avps(nested_groups(room)).value());
  ASSERT_LE(encode(message).size(), kMaxMessageBytes);
  node_.on_connect(kPcscf, now_);
  EXPECT_EQ(result_code(reply(kPcscf, message)), result::kSuccess);

  // Groups are arrays down to kMaxGroupDepth, hex below.
  const std::string& line = events_.at(0);
  size_t groups = 0;
  for (size_t at = line.find(R"("Failed-AVP")"); at != std::string::npos;
       at = line.find(R"("Failed-AVP")", at + 1)) {
    ++groups;
  }
  EXPECT_EQ(groups, kMaxGroupDepth + 1);
  EXPECT_LT(line.size(), 6 * kMaxMessageBytes);
}

TEST_F(BaseProtocol, RefusesGroupsBelowTheLimit) {
  connect(kPcscf, pcscf_);
  const auto nested = [](unsigned levels) {
    AvpList inner;
    inner.add(avp::kVendorId, kVendor3gpp);
    for (unsigned i = 1; i < levels; ++i) {
      const AvpList group = inner;
      inner = AvpList();
      inner.add(avp::kVendorId, kVendor3gpp).add(avp::kVendorSpecificApplicationId, group);
    }
    AvpList out;
    out.add(avp::kVendorSpecificApplicationId, inner);
    return out;
  };
  Message request = pcscf_.device_watchdog();
  request.avps.append(nested(kMaxGroupDepth));
  EXPECT_EQ(result_code(reply(kPcscf, request)), 2001U);
  request = pcscf_.device_watchdog();
  request.avps.append(nested(kMaxGroupDepth + 1));
  EXPECT_EQ(result_code(reply(kPcscf, request)), 5004U);
}

TEST_F(BaseProtocol, RefusesBadControlCommands) {
  connect_all();
  for (const std::string_view line :
       {"", "help", "asr", "asr s x", "rtr", "rtr i x", "dpr", "dpr pcscf.ims.test x", "drop",
        "drop other.ims.test", "answer", "answer CER normal", "answer ASR normal", "answer AAR",
        "answer AAR normal 1", "answer AAR result", "answer AAR result x", "answer AAR odd 5063"}) {
    EXPECT_NE(run_command(node_, line).find(R"("ok":false,"error":")"), std::string::npos) << line;
  }
  EXPECT_TRUE(closed_.empty());
}

// RFC 6733 7.1.3: a protocol error only goes into an answer with the E bit.
TEST_F(BaseProtocol, ForcesAProtocolError) {
  connect_all();
  EXPECT_EQ(run_command(node_, "answer LIR result 3004"), R"({"ok":true})");
  EXPECT_EQ(to_hex(reply(kIcscf, encode(icscf_.location_info(kTelImpu)))),
            to_hex(wire("01 000064 60 00012e 01000000 00000008 00000008"
                        "00000107 40 00001a 'icscf.ims.test;7;1' 0000"
                        "00000108 40 000015 'core.ims.test' 000000"
                        "00000128 40 000010 'ims.test'"
                        "0000010c 40 00000c 00000bbc")));
}

TEST_F(BaseProtocol, ControlsConnections) {
  connect_all();
  EXPECT_EQ(run_command(node_, "peers"),
            R"({"ok":true,"peers":[{"host":"pcscf.ims.test"},{"host":"icscf.ims.test"},)"
            R"({"host":"scscf.ims.test"}]})");
  EXPECT_EQ(run_command(node_, "drop icscf.ims.test"), R"({"ok":true})");
  EXPECT_EQ(closed_, std::vector<LinkId>{kIcscf});
  EXPECT_EQ(run_command(node_, "dpr scscf.ims.test 1"), R"({"ok":true})");
  const Message request = decode(last_sent(kScscf)).value();
  EXPECT_TRUE(request.is(Command::disconnect_peer));
  EXPECT_EQ(request.avps.u32(avp::kDisconnectCause), 1U);
}

}  // namespace
}  // namespace gstack::fake_diameter
