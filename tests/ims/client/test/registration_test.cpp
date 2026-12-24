// The rows of ims.md 2.3 and the rules behind them, against handwritten answers.
#include "tests/ims/client/registration.h"

#include <fmt/format.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <set>
#include <string>
#include <vector>

#include "tests/ims/client/digest.h"
#include "tests/ims/client/test/fake_network.h"
#include "tests/ims/client/text.h"

namespace gstack::ims_client {
namespace {

using std::chrono::milliseconds;
using std::chrono::seconds;

// The response that the S-CSCF computes from XRES (RFC 3310, 3.3). digest_response() is checked
// against RFC 2617.
std::string expected_response(const SipMessage& message, std::string_view res) {
  const std::vector<Param> params = authorization(message);
  std::string password(8, '\0');
  std::vector<uint8_t> bytes(8);
  EXPECT_TRUE(from_hex(res, bytes));
  std::ranges::copy(bytes, password.begin());
  return digest_response({.username = parameter(params, "username"),
                          .realm = parameter(params, "realm"),
                          .uri = parameter(params, "uri"),
                          .nonce = parameter(params, "nonce"),
                          .algorithm = parameter(params, "algorithm"),
                          .opaque = {},
                          .password = password,
                          .cnonce = parameter(params, "cnonce"),
                          .nonce_count = *parse_number<uint32_t>(parameter(params, "nc"), 16),
                          .qop_auth = parameter(params, "qop") == "auth"},
                         "REGISTER");
}

bool contains(const std::string& text, std::string_view part) {
  return text.find(part) != std::string::npos;
}

// Everything after "ipsec-3gpp;" of a Security-Client with one offer.
std::vector<Param> security_client_of(const SipMessage& message) {
  return parse_params(message.header_or("Security-Client", ""), ';');
}

class RegistrationTest : public ClientTest {
 protected:
  RegistrationTest() { config_.subscribe = false; }

  // A new request with this sent-by and what follows it in the Via.
  std::string message(std::string_view via) {
    ++messages_;
    return fmt::format(
        "MESSAGE sip:a@10.46.0.10 SIP/2.0\r\nVia: SIP/2.0/UDP {};branch=z9hG4bK{}\r\n"
        "From: <sip:b@ims.test>;tag=1\r\nTo: <sip:a@ims.test>\r\nCall-ID: m{}\r\n"
        "CSeq: 1 MESSAGE\r\n\r\n",
        via, messages_, messages_);
  }
  int messages_ = 0;

  // From the REGISTER that starts it to the 200; the number selects challenge and SAs.
  void authenticate(unsigned number, uint32_t expires = 3240) {
    reply(expect("REGISTER"), "401 Unauthorized", challenge(kChallenges.at(number), number));
    const Sent answer = expect("REGISTER");
    reply(answer, "200 OK", accepted(answer, expires));
  }
};

TEST_F(RegistrationTest, Row1AnnouncesSecurityWithoutProtection) {
  execute("register");
  const Sent first = expect("REGISTER");
  EXPECT_EQ(first.flow, (Flow{.local_port = 5060, .remote_port = 5060}));
  const SipMessage& m = first.message;
  EXPECT_EQ(m.uri(), "sip:ims.test");
  EXPECT_TRUE(contains(m.header_or("Via", ""), "SIP/2.0/UDP 10.46.0.10:5060;branch=z9hG4bK"));
  EXPECT_TRUE(m.header_or("Via", "").ends_with(";rport"));  // TS 24.229, 5.1.1.2.1 d)
  EXPECT_TRUE(contains(m.header_or("From", ""), "<sip:001010000000001@ims.test>;tag="));
  EXPECT_EQ(m.header_or("To", ""), "<sip:001010000000001@ims.test>");
  EXPECT_EQ(m.header_or("Expires", ""), "600000");
  EXPECT_EQ(m.header_or("Authorization", ""),
            R"(Digest username="001010000000001@ims.test",realm="ims.test",uri="sip:ims.test",)"
            R"(nonce="",response="")");
  EXPECT_TRUE(m.lists_token("Supported", "path"));
  EXPECT_TRUE(m.lists_token("Require", "sec-agree"));
  EXPECT_TRUE(m.lists_token("Proxy-Require", "sec-agree"));
  EXPECT_EQ(m.header("Security-Verify"), nullptr);
  EXPECT_EQ(m.header("P-Access-Network-Info"), nullptr);  // only over an SA

  const Result<NameAddr> contact = parse_name_addr(m.header_or("Contact", ""));
  ASSERT_TRUE(contact);
  const Result<Uri> uri = parse_uri(contact.value().uri);
  ASSERT_TRUE(uri);
  EXPECT_EQ(uri.value().host, "10.46.0.10");
  EXPECT_EQ(uri.value().port, 5060);
  const std::vector<Param>& features = contact.value().params;
  EXPECT_EQ(parameter(features, "+sip.instance"), "<urn:gsma:imei:00440123-456789-0>");
  EXPECT_EQ(parameter(features, "+g.3gpp.icsi-ref"), "urn%3Aurn-7%3A3gpp-service.ims.icsi.mmtel");
  EXPECT_NE(find_param(features, "audio"), nullptr);

  const std::vector<Param> offer = security_client_of(m);
  EXPECT_EQ(parameter(offer, "alg"), "hmac-sha-1-96");
  EXPECT_EQ(parameter(offer, "ealg"), "null");
  EXPECT_EQ(parameter(offer, "spi-c").size(), 10U);
  EXPECT_EQ(parameter(offer, "spi-s").size(), 10U);
  EXPECT_NE(parameter(offer, "spi-c"), parameter(offer, "spi-s"));
  EXPECT_NE(parameter(offer, "port-c"), parameter(offer, "port-s"));
  EXPECT_TRUE(network_.sas.empty());
}

TEST_F(RegistrationTest, Rows6And7AnswerOverTheNewAssociations) {
  execute("register");
  const Sent first = expect("REGISTER");
  reply(first, "401 Unauthorized", challenge(kChallenges[0]));

  // CK and IK of the challenge, the P-CSCF's SPIs and ports, our own from Security-Client.
  ASSERT_EQ(network_.sas.size(), 1U);
  EXPECT_EQ(network_.sas[0].ck, kChallenges[0].ck);
  EXPECT_EQ(network_.sas[0].ik, kChallenges[0].ik);
  const SaSet& sa = network_.sas[0].sa;
  EXPECT_EQ(sa.pcscf.spi_c, 1073741824U);
  EXPECT_EQ(sa.pcscf.port_s, 6100);
  const std::vector<Param> offer = security_client_of(first.message);
  EXPECT_EQ(parameter(offer, "spi-c"), fmt::format("{}", sa.ue.spi_c));
  EXPECT_EQ(parameter(offer, "spi-s"), fmt::format("{}", sa.ue.spi_s));
  EXPECT_EQ(parameter(offer, "port-c"), fmt::format("{}", sa.ue.port_c));
  EXPECT_EQ(parameter(offer, "port-s"), fmt::format("{}", sa.ue.port_s));
  EXPECT_EQ(network_.guarded_ports, (std::set<uint16_t>{sa.ue.port_c, sa.ue.port_s}));

  const Sent second = expect("REGISTER");
  EXPECT_EQ(second.flow, (Flow{.local_port = sa.ue.port_c, .remote_port = 6100}));
  const SipMessage& m = second.message;
  EXPECT_EQ(m.header_or("Call-ID", ""), first.message.header_or("Call-ID", "x"));
  EXPECT_EQ(m.cseq()->number, first.message.cseq()->number + 1);
  EXPECT_EQ(m.header_or("Security-Client", ""), first.message.header_or("Security-Client", "x"));
  EXPECT_EQ("Security-Server: " + m.header_or("Security-Verify", "") + "\r\n",
            challenge(kChallenges[0]).substr(challenge(kChallenges[0]).find("Security-Server")));
  EXPECT_TRUE(contains(m.header_or("Via", ""), fmt::format("10.46.0.10:{};", sa.ue.port_s)));
  EXPECT_FALSE(contains(m.header_or("Via", ""), "rport"));
  EXPECT_TRUE(contains(m.header_or("Contact", ""), fmt::format("@10.46.0.10:{}>", sa.ue.port_s)));
  EXPECT_EQ(m.header_or("P-Access-Network-Info", ""), "3GPP-NR-TDD");
  const std::vector<Param> params = authorization(m);
  EXPECT_EQ(parameter(params, "nonce"), kChallenges[0].nonce);
  EXPECT_EQ(parameter(params, "nc"), "00000001");
  EXPECT_EQ(parameter(params, "auts"), "<none>");
  EXPECT_EQ(parameter(params, "response"), expected_response(m, kChallenges[0].res));
}

TEST_F(RegistrationTest, Row10TakesOverTheIdentitiesAndTheRoute) {
  register_ue();
  execute("call 07700900456");
  const Sent invite = expect("INVITE");
  const SaSet& sa = network_.sas.at(0).sa;
  EXPECT_EQ(invite.message.headers("Route"),
            (std::vector<std::string>{"<sip:10.46.0.1:6100;lr>", "<sip:orig@127.0.0.1:5062;lr>"}));
  EXPECT_TRUE(contains(invite.message.header_or("From", ""), "<sip:+447700900123@ims.test>;tag="));
  EXPECT_EQ(invite.flow, (Flow{.local_port = sa.ue.port_c, .remote_port = 6100}));
}

TEST_F(RegistrationTest, Row11SubscribesOverTheAssociations) {
  config_.subscribe = true;
  start();
  execute("register");
  authenticate(0);
  const Sent subscribe = expect("SUBSCRIBE");
  const SipMessage& m = subscribe.message;
  EXPECT_EQ(m.uri(), "sip:+447700900123@ims.test");
  EXPECT_EQ(m.header_or("Event", ""), "reg");
  EXPECT_EQ(m.header_or("Expires", ""), "600000");
  EXPECT_EQ(m.header_or("To", ""), "<sip:+447700900123@ims.test>");
  // RFC 3329, 2.3.1.
  EXPECT_TRUE(m.lists_token("Require", "sec-agree"));
  EXPECT_TRUE(m.lists_token("Proxy-Require", "sec-agree"));
  EXPECT_TRUE(contains(m.header_or("Security-Verify", ""), "spi-c=1073741824;"));
}

TEST_F(RegistrationTest, ReportsTheResult) {
  execute("register");
  authenticate(0);
  const auto line = event("registered");
  ASSERT_TRUE(line);
  EXPECT_TRUE(contains(*line, R"("expires":3240,"initial":true,"authenticated":true)"));
  EXPECT_TRUE(contains(*line, R"("security":"hmac-sha-1-96/null")"));
  EXPECT_TRUE(
      contains(*line, R"("public_ids":["sip:+447700900123@ims.test","tel:+447700900123"])"));
  EXPECT_TRUE(contains(*line, R"("port_pc":5100,"port_ps":6100)"));
}

// TS 33.203, 7.1: no unprotected message on the protected ports, nothing but answers to unprotected
// REGISTER requests on the other one. The BYE is what Kamailio sends for a lost QoS flow (6.4).
TEST_F(RegistrationTest, DiscardsWhatCameOverTheWrongPath) {
  execute("register");
  const Sent first = expect("REGISTER");
  reply(first, "401 Unauthorized", challenge(kChallenges[0]));
  const Sent answer = expect("REGISTER");
  const SaSet sa = network_.sas.at(0).sa;
  const auto discarded = [this] { return event("discarded").value_or("nothing discarded"); };

  reply_over({.local_port = 5060, .remote_port = 5060}, answer, "200 OK", accepted(answer));
  EXPECT_TRUE(contains(discarded(), "unprotected response to a protected request"));
  reply_over({.local_port = sa.ue.port_s, .remote_port = 6100}, answer, "200 OK", accepted(answer));
  EXPECT_TRUE(contains(discarded(), "no security association between these ports"));
  reply(answer, "200 OK", accepted(answer));
  EXPECT_TRUE(event("registered"));

  deliver(
      "BYE sip:a@10.46.0.10 SIP/2.0\r\nVia: SIP/2.0/UDP 10.46.0.1;branch=z9hG4bK1\r\n"
      "From: <sip:b@ims.test>;tag=1\r\nTo: <sip:a@ims.test>;tag=2\r\nCall-ID: c\r\n"
      "CSeq: 1 BYE\r\n\r\n",
      {.local_port = 5060, .remote_port = 5060});
  EXPECT_TRUE(contains(discarded(), "unprotected request"));
  expect_silence();
}

// TS 33.203, 7.1, UDP case: received on port_us, answered from port_uc to port_ps, which the Via
// names (RFC 3261, 18.2.2). rport is ignored (TS 24.229, 5.2.2.2, NOTE 3). A Via with a name gets
// the address that the request came from (RFC 3261, 18.2.1).
TEST_F(RegistrationTest, AnswersOverTheSecurityAssociationsOfTheRequest) {
  register_ue();
  const SaSet sa = network_.sas.at(0).sa;
  deliver(message("10.46.0.1:6100;rport"), protected_flow());
  const Sent answer = expect("200");
  EXPECT_EQ(answer.flow, (Flow{.local_port = sa.ue.port_c, .remote_port = 6100}));
  EXPECT_FALSE(contains(answer.message.header_or("Via", ""), "received"));
  deliver(message("pcscf.ims.test:6100"), protected_flow());
  EXPECT_TRUE(contains(expect("200").message.header_or("Via", ""), ";received=10.46.0.1"));
  EXPECT_FALSE(event("deviation"));

  // TCP: over the connection that the P-CSCF made.
  Flow connection = protected_flow();
  connection.protocol = Protocol::tcp;
  deliver(message("10.46.0.1:6100"), connection);
  EXPECT_EQ(expect("200").flow, connection);
}

// Row "UE'de MAC hatası": empty response without auts, on the same path, with a new
// Security-Client.
TEST_F(RegistrationTest, ReportsAWrongMacTwiceAndThenGivesUp) {
  TestChallenge wrong = kChallenges[0];
  std::string nonce(wrong.nonce);
  nonce[nonce.size() - 5] = 'B';  // inside MAC-A
  wrong.nonce = nonce;
  execute("register");
  Sent last = expect("REGISTER");
  for (int i = 0; i < 2; ++i) {
    reply(last, "401 Unauthorized", challenge(wrong));
    const Sent report = expect("REGISTER");
    EXPECT_EQ(report.flow, (Flow{.local_port = 5060, .remote_port = 5060}));
    const std::vector<Param> params = authorization(report.message);
    EXPECT_EQ(parameter(params, "nonce"), wrong.nonce);
    EXPECT_EQ(parameter(params, "response"), "");
    EXPECT_EQ(parameter(params, "auts"), "<none>");
    EXPECT_EQ(report.message.header_or("Call-ID", ""), last.message.header_or("Call-ID", "x"));
    for (const char* name : {"spi-c", "spi-s", "port-c"}) {  // TS 24.229, 5.1.1.5.3
      EXPECT_NE(parameter(security_client_of(report.message), name),
                parameter(security_client_of(last.message), name));
    }
    EXPECT_TRUE(network_.sas.empty());
    last = report;
  }
  reply(last, "401 Unauthorized", challenge(wrong));
  EXPECT_TRUE(contains(event("registration_failed").value_or(""), "third invalid challenge"));
  expect_silence();
}

// Row "UE'de SQN hatası": all three forms; the next challenge is answered normally.
TEST_F(RegistrationTest, ReportsAWrongSequenceNumberInEachForm) {
  for (const AutsForm form :
       {AutsForm::empty_response, AutsForm::no_response, AutsForm::computed_response}) {
    config_.auts_form = form;
    config_.sqn = 0x3F;  // SEQ 1: the first challenge is not newer, the second one is
    start();
    execute("register");
    reply(expect("REGISTER"), "401 Unauthorized", challenge(kChallenges[0]));
    const Sent report = expect("REGISTER");
    EXPECT_EQ(report.flow.local_port, 5060);
    const std::vector<Param> params = authorization(report.message);
    EXPECT_EQ(parameter(params, "auts").size(), 20U);  // 14 octets in base64
    const std::string response = parameter(params, "response");
    if (form == AutsForm::empty_response) {
      EXPECT_EQ(response, "");
    } else if (form == AutsForm::no_response) {
      EXPECT_EQ(response, "<none>");
    } else {
      EXPECT_EQ(response.size(), 32U);
    }
    EXPECT_TRUE(network_.sas.empty());
    reply(report, "401 Unauthorized", challenge(kChallenges[1]));
    const Sent answer = expect("REGISTER");
    EXPECT_EQ(parameter(authorization(answer.message), "response"),
              expected_response(answer.message, kChallenges[1].res));
    reply(answer, "200 OK", accepted(answer));
    EXPECT_TRUE(event("registered"));
  }
}

// Row "response yanlış".
TEST_F(RegistrationTest, AWrongResponseFailsAndRemovesTheAssociations) {
  execute("register fault=wrong-response");
  reply(expect("REGISTER"), "401 Unauthorized", challenge(kChallenges[0]));
  const Sent answer = expect("REGISTER");
  EXPECT_NE(parameter(authorization(answer.message), "response"),
            expected_response(answer.message, kChallenges[0].res));
  EXPECT_EQ(network_.sas.size(), 1U);
  reply(answer, "403 Authentication Failed");
  EXPECT_TRUE(contains(event("registration_failed").value_or(""), R"("status":403)"));
  EXPECT_TRUE(network_.sas.empty());
  EXPECT_EQ(network_.open_ports, std::set<uint16_t>{5060});
  EXPECT_TRUE(network_.guarded_ports.empty());
  expect_silence();
}

// Row "IK yanlış türetilmiş": the P-CSCF drops the request, so nothing comes back.
TEST_F(RegistrationTest, AWrongIntegrityKeyEndsWithATimeout) {
  execute("register fault=wrong-ik");
  reply(expect("REGISTER"), "401 Unauthorized", challenge(kChallenges[0]));
  ASSERT_EQ(network_.sas.size(), 1U);
  EXPECT_EQ(network_.sas[0].ck, kChallenges[0].ck);
  EXPECT_NE(network_.sas[0].ik, kChallenges[0].ik);
  network_.advance(seconds(128));
  EXPECT_TRUE(contains(event("registration_failed").value_or(""), "no response"));
  EXPECT_TRUE(network_.sas.empty());
}

TEST_F(RegistrationTest, MayLeaveAChallengeUnanswered) {
  execute("register fault=ignore-challenge");
  reply(expect("REGISTER"), "401 Unauthorized", challenge(kChallenges[0]));
  expect_silence();
  EXPECT_TRUE(event("challenge_ignored"));
  execute("register");  // a new one is possible at once
  authenticate(0);
  EXPECT_TRUE(event("registered"));
}

// Row "Security-Client yok".
TEST_F(RegistrationTest, RegistersWithoutIpsec) {
  config_.security = SecurityMode::none;
  start();
  execute("register");
  const Sent first = expect("REGISTER");
  EXPECT_EQ(first.message.header("Security-Client"), nullptr);
  EXPECT_EQ(first.message.header("Require"), nullptr);
  EXPECT_FALSE(first.message.lists_token("Supported", "sec-agree"));
  reply(first, "401 Unauthorized",
        fmt::format("WWW-Authenticate: Digest realm=\"ims.test\", nonce=\"{}\", "
                    "algorithm=AKAv1-MD5, qop=\"auth\"\r\n",
                    kChallenges[0].nonce));
  const Sent answer = expect("REGISTER");
  EXPECT_EQ(answer.flow, (Flow{.local_port = 5060, .remote_port = 5060}));
  EXPECT_EQ(parameter(authorization(answer.message), "response"),
            expected_response(answer.message, kChallenges[0].res));
  reply(answer, "200 OK", accepted(answer));
  EXPECT_TRUE(contains(event("registered").value_or(""), R"("security":"none")"));
  EXPECT_TRUE(network_.sas.empty());

  // Now requests arrive on the unprotected port, and ours leave from it without RFC 3329 headers.
  // The answer goes to the port of the Via, or back to the source with rport (RFC 3581, 4).
  const Flow unprotected{.local_port = 5060, .remote_port = 5080};
  deliver(message("10.46.0.1"), unprotected);
  EXPECT_EQ(expect("200").flow, (Flow{.local_port = 5060, .remote_port = 5060}));
  deliver(message("10.46.0.1:5070"), unprotected);
  EXPECT_EQ(expect("200").flow, (Flow{.local_port = 5060, .remote_port = 5070}));
  deliver(message("10.46.0.1:5070;rport"), unprotected);
  EXPECT_EQ(expect("200").flow, unprotected);
  execute("call +447700900456");
  const Sent invite = expect("INVITE");
  EXPECT_EQ(invite.flow, (Flow{.local_port = 5060, .remote_port = 5060}));
  EXPECT_EQ(invite.message.header("Security-Verify"), nullptr);
}

TEST_F(RegistrationTest, ReportsThatTheNetworkWantsIpsec) {
  for (const auto& [mode, status] :
       {std::pair{SecurityMode::none, 421}, std::pair{SecurityMode::announced, 494}}) {
    config_.security = mode;
    start();
    execute("register");
    const Sent first = expect("REGISTER");
    EXPECT_EQ(first.message.header("Security-Client"), nullptr);
    EXPECT_EQ(first.message.lists_token("Supported", "sec-agree"), mode == SecurityMode::announced);
    reply(first, fmt::format("{} Security Agreement Required", status),
          "Require: sec-agree\r\nSecurity-Server: ipsec-3gpp;q=0.1;alg=hmac-sha-1-96\r\n");
    ASSERT_FALSE(events_.empty());
    EXPECT_EQ(events_.front().first, "security_required");
    EXPECT_TRUE(contains(events_.front().second, R"("require":["sec-agree"])"));
    EXPECT_TRUE(
        contains(event("registration_failed").value_or(""), fmt::format("\"status\":{}", status)));
  }
}

// TS 24.229, 5.1.1.5.1, step 3: a new REGISTER with a new Call-ID.
TEST_F(RegistrationTest, StartsOverWithoutAUsableSecurityServer) {
  std::string useless = challenge(kChallenges[0]);
  useless.replace(useless.find("hmac-sha-1-96"), 13, "hmac-md5-96");
  execute("register");
  const Sent first = expect("REGISTER");
  reply(first, "401 Unauthorized", useless);
  const Sent second = expect("REGISTER");
  EXPECT_NE(second.message.header_or("Call-ID", ""), first.message.header_or("Call-ID", ""));
  EXPECT_EQ(parameter(authorization(second.message), "nonce"), "");
  std::string again = challenge(kChallenges[1]);
  again.replace(again.find("hmac-sha-1-96"), 13, "hmac-md5-96");
  reply(second, "401 Unauthorized", again);
  EXPECT_TRUE(event("registration_failed"));
  expect_silence();
}

TEST_F(RegistrationTest, AcceptsALongerMinimum) {
  execute("register expires=300");
  const Sent first = expect("REGISTER");
  EXPECT_EQ(first.message.header_or("Expires", ""), "300");
  reply(first, "423 Interval Too Brief", "Min-Expires: 600\r\n");
  EXPECT_EQ(expect("REGISTER").message.header_or("Expires", ""), "600");
}

// A network that raises its minimum each time must not keep the client busy for ever.
TEST_F(RegistrationTest, ASecond423EndsTheAttempt) {
  execute("register expires=300");
  reply(expect("REGISTER"), "423 Interval Too Brief", "Min-Expires: 600\r\n");
  reply(expect("REGISTER"), "423 Interval Too Brief", "Min-Expires: 1200\r\n");
  EXPECT_TRUE(contains(event("registration_failed").value_or(""), R"("status":423)"));
  expect_silence();
}

// TS 24.229, 5.1.1.4.1, with the times of ims.md 2.5: 3240 s are renewed after 2640 s.
TEST_F(RegistrationTest, RenewsInTime) {
  for (const auto& [granted, renewal] :
       {std::pair{3240U, 2640}, std::pair{1200U, 600}, std::pair{540U, 270}}) {
    start();
    execute("register");
    authenticate(0, granted);
    network_.advance(seconds(renewal) - milliseconds(1));
    expect_silence();
    network_.advance(milliseconds(1));
    expect("REGISTER");
  }
}

// ims.md 2.5, first row: the same nonce with the next nc, accepted without a challenge.
TEST_F(RegistrationTest, RenewsWithTheLastNonce) {
  register_ue();
  const SaSet before = network_.sas.at(0).sa;
  execute("register");
  const Sent renewal = expect("REGISTER");
  EXPECT_EQ(renewal.flow, (Flow{.local_port = before.ue.port_c, .remote_port = 6100}));
  const std::vector<Param> params = authorization(renewal.message);
  EXPECT_EQ(parameter(params, "nonce"), kChallenges[0].nonce);
  EXPECT_EQ(parameter(params, "nc"), "00000002");
  EXPECT_EQ(parameter(params, "response"), expected_response(renewal.message, kChallenges[0].res));
  EXPECT_TRUE(contains(renewal.message.header_or("Security-Verify", ""), "spi-c=1073741824;"));
  const std::vector<Param> offer = security_client_of(renewal.message);
  EXPECT_NE(parameter(offer, "port-c"), fmt::format("{}", before.ue.port_c));
  EXPECT_EQ(parameter(offer, "port-s"), fmt::format("{}", before.ue.port_s));  // TS 33.203, 7.4.0
  reply(renewal, "200 OK", accepted(renewal));
  EXPECT_TRUE(contains(event("registered").value_or(""), R"("authenticated":false)"));
  ASSERT_EQ(network_.sas.size(), 1U);
  EXPECT_EQ(network_.sas[0].sa.ue.spi_c, before.ue.spi_c);

  // Second row: a phone that sends its last answer again.
  execute("register nc=repeat");
  EXPECT_EQ(parameter(authorization(expect("REGISTER").message), "nc"), "00000002");
}

// ims.md 2.5, the SA change; TS 33.203, 7.4.1a.
TEST_F(RegistrationTest, ChangesTheAssociationsWithARenewal) {
  register_ue();
  const SaSet old = network_.sas.at(0).sa;
  execute("register");
  const Sent renewal = expect("REGISTER");

  // The challenge comes over the old SAs. Unprotected, as Kamailio sends it unless its script calls
  // ipsec_forward first, it does not count.
  reply_over({.local_port = old.ue.port_s, .remote_port = 6100}, renewal, "401 Unauthorized",
             challenge(kChallenges[1], 1));
  EXPECT_TRUE(event("discarded"));
  expect_silence();
  reply(renewal, "401 Unauthorized", challenge(kChallenges[1], 1));
  ASSERT_EQ(network_.sas.size(), 2U);
  const SaSet fresh = network_.sas[1].sa;
  EXPECT_EQ(network_.sas[1].ik, kChallenges[1].ik);
  EXPECT_EQ(fresh.ue.port_s, old.ue.port_s);
  EXPECT_NE(fresh.ue.port_c, old.ue.port_c);

  // The answer goes over the new ones, everything else still over the old ones.
  const Sent answer = expect("REGISTER");
  EXPECT_EQ(answer.flow, (Flow{.local_port = fresh.ue.port_c, .remote_port = 6100}));
  EXPECT_TRUE(contains(answer.message.header_or("Security-Verify", ""), "port-c=5101"));
  execute("call sip:b@ims.test");
  EXPECT_EQ(expect("INVITE").flow.local_port, old.ue.port_c);

  // The 200 must come over the new ones.
  reply_over({.local_port = old.ue.port_s, .remote_port = 5100}, answer, "200 OK",
             accepted(answer));
  EXPECT_TRUE(contains(event("discarded").value_or(""), "wrong security association"));
  reply(answer, "200 OK", accepted(answer));
  EXPECT_TRUE(event("registered"));
  EXPECT_EQ(network_.sas.size(), 2U);

  // The old ones go with the first message over the new ones, once their INVITE has an answer.
  deliver(message("10.46.0.1:6100"), protected_flow());
  EXPECT_EQ(expect("200").flow, (Flow{.local_port = fresh.ue.port_c, .remote_port = 6100}));
  EXPECT_EQ(network_.sas.size(), 2U);
  network_.advance(seconds(129));  // the INVITE times out
  ASSERT_EQ(network_.sas.size(), 1U);
  EXPECT_EQ(network_.sas[0].sa.ue.spi_c, fresh.ue.spi_c);
  EXPECT_EQ(network_.guarded_ports, (std::set<uint16_t>{fresh.ue.port_c, fresh.ue.port_s}));
}

// TS 33.203, 7.4.1a: a pending transaction of the network keeps the old set alive as well.
TEST_F(RegistrationTest, OldAssociationsWaitForARequestThatWeStillHaveToAnswer) {
  config_.answer = false;
  start();
  register_ue();
  const SaSet old = network_.sas.at(0).sa;
  const std::string offer =
      "v=0\r\nc=IN IP4 10.46.0.11\r\nm=audio 50000 RTP/AVP 96\r\na=rtpmap:96 EVS/16000/1\r\n";
  deliver(fmt::format("INVITE sip:a@10.46.0.10 SIP/2.0\r\n"
                      "Via: SIP/2.0/UDP 10.46.0.1:6100;branch=z9hG4bKinv\r\n"
                      "Record-Route: <sip:10.46.0.1:6100;lr>\r\nFrom: <sip:b@ims.test>;tag=1\r\n"
                      "To: <sip:a@ims.test>\r\nCall-ID: i\r\nCSeq: 1 INVITE\r\n"
                      "Contact: <sip:b@10.46.0.11>\r\nContent-Length: {}\r\n\r\n{}",
                      offer.size(), offer),
          protected_flow());
  expect("100");
  expect("180");
  execute("register");
  authenticate(1);
  deliver(message("10.46.0.1:6100"), protected_flow());
  expect("200");
  network_.advance(seconds(20));
  EXPECT_EQ(network_.sas.size(), 2U);
  execute("answer");
  EXPECT_EQ(expect("200").flow.local_port, old.ue.port_c);  // over the SAs of the request
  network_.advance(seconds(1));
  EXPECT_EQ(network_.sas.size(), 1U);
}

// ims.md 10.1, criterion 2: never more than two sets, i.e. 8 SAs.
TEST_F(RegistrationTest, KeepsAtMostTwoSetsOverManyRenewals) {
  config_.sqn = 0;
  register_ue();
  for (unsigned i = 1; i < 3; ++i) {
    execute("register");
    reply(expect("REGISTER"), "401 Unauthorized", challenge(kChallenges[i], i));
    EXPECT_EQ(network_.sas.size(), 2U);
    const Sent answer = expect("REGISTER");
    reply(answer, "200 OK", accepted(answer));
    EXPECT_EQ(network_.sas.size(), 2U);
  }
}

// Without any message over the new ones the old set still ends with its lifetime.
TEST_F(RegistrationTest, OldAssociationsEndWithTheirLifetime) {
  config_.renew = false;
  start();
  execute("register");
  authenticate(0, 100);
  network_.advance(seconds(50));
  execute("register");
  authenticate(1, 1000);
  EXPECT_EQ(network_.sas.size(), 2U);
  network_.advance(seconds(79));  // 100 s and 30 s more, since the first 200
  EXPECT_EQ(network_.sas.size(), 2U);
  network_.advance(seconds(1));
  EXPECT_EQ(network_.sas.size(), 1U);
}

// TS 33.203, 7.4.1a: the old SAs protect the refusal, and it removes the new ones.
TEST_F(RegistrationTest, AFailedRenewalKeepsTheRegistration) {
  register_ue();
  const SaSet old = network_.sas.at(0).sa;
  execute("register");
  reply(expect("REGISTER"), "401 Unauthorized", challenge(kChallenges[1], 1));
  reply_over(protected_flow(old), expect("REGISTER"), "420 Bad Extension");
  EXPECT_TRUE(contains(event("registration_failed").value_or(""), R"("initial":false)"));
  ASSERT_EQ(network_.sas.size(), 1U);
  EXPECT_EQ(network_.sas[0].sa.ue.spi_c, old.ue.spi_c);
  execute("call sip:b@ims.test");
  EXPECT_EQ(expect("INVITE").flow.local_port, old.ue.port_c);
}

// The S-CSCF may challenge the answer again. TS 24.229, 5.2.2.2 sends that 401 over the SAs of the
// request, TS 33.203, 7.4.1a over the old ones: both are right.
TEST_F(RegistrationTest, ASecondChallengeMayComeOverEitherSet) {
  for (const bool over_old : {true, false}) {
    start();
    network_.sas.clear();
    register_ue();
    const SaSet old = network_.sas.at(0).sa;
    execute("register");
    reply(expect("REGISTER"), "401 Unauthorized", challenge(kChallenges[1], 1));
    const Sent answer = expect("REGISTER");
    reply_over(over_old ? protected_flow(old) : protected_flow(), answer, "401 Unauthorized",
               challenge(kChallenges[2], 2));
    const Sent second = expect("REGISTER");
    EXPECT_EQ(parameter(authorization(second.message), "nonce"), kChallenges[2].nonce);
    EXPECT_EQ(network_.sas.size(), 2U);  // the unfinished set is gone
    EXPECT_FALSE(event("deviation"));
  }
}

// TS 24.229, 5.1.1.4.1 (503: NG.114, 2.2.1.6): these answers, and none at all, lead to a new
// initial registration.
TEST_F(RegistrationTest, StartsOverIfTheNetworkForgotTheUe) {
  for (const char* status : {"403 Forbidden", "408 Request Timeout", "500 Server Internal Error",
                             "503 Service Unavailable", "504 Server Time-out"}) {
    start();
    network_.sent.clear();
    execute("register");
    authenticate(0);
    execute("register");
    reply(expect("REGISTER"), status);
    const Sent initial = expect("REGISTER");
    EXPECT_EQ(initial.flow.local_port, 5060) << status;
    EXPECT_EQ(parameter(authorization(initial.message), "nonce"), "") << status;
  }
}

TEST_F(RegistrationTest, NoAnswerOverTheAssociationsEndsThem) {
  register_ue();
  execute("call sip:b@ims.test");
  execute("register");
  network_.sent.clear();
  network_.advance(seconds(128));
  EXPECT_TRUE(network_.sas.empty());
  EXPECT_EQ(network_.open_ports, std::set<uint16_t>{5060});
  EXPECT_EQ(network_.sent.back().message.method(), "REGISTER");
  EXPECT_EQ(network_.sent.back().flow.local_port, 5060);
  EXPECT_TRUE(std::ranges::any_of(events_, [](const auto& e) { return e.first == "ended"; }));
}

TEST_F(RegistrationTest, AnInitialRegistrationReplacesTheOldOne) {
  register_ue();
  execute("register initial");
  const Sent first = expect("REGISTER");
  EXPECT_EQ(first.flow, (Flow{.local_port = 5060, .remote_port = 5060}));
  EXPECT_EQ(first.message.header("Security-Verify"), nullptr);
  EXPECT_EQ(parameter(authorization(first.message), "nonce"), "");
  reply(first, "401 Unauthorized", challenge(kChallenges[1], 1));
  const Sent answer = expect("REGISTER");
  reply(answer, "200 OK", accepted(answer));
  EXPECT_TRUE(contains(event("registered").value_or(""), R"("initial":true)"));
  execute("call sip:b@ims.test");
  EXPECT_EQ(expect("INVITE").flow.local_port, network_.sas.back().sa.ue.port_c);
}

// Without a challenge there are no SAs, and nothing may leave unprotected (TS 33.203, 7.4.0).
TEST_F(RegistrationTest, RefusesAnAcceptanceWithoutAuthentication) {
  execute("register");
  const Sent first = expect("REGISTER");
  reply(first, "200 OK", accepted(first));
  EXPECT_TRUE(contains(event("registration_failed").value_or(""), "without an authentication"));
  EXPECT_FALSE(client_->execute("call sip:b@ims.test"));
  expect_silence();
}

// RFC 3261, 10.3, step 8: the 200 lists every binding with its time.
TEST_F(RegistrationTest, NeedsItsOwnBindingInTheResponse) {
  const auto respond = [this](const std::string& contacts) {
    start();
    network_.sas.clear();
    execute("register");
    reply(expect("REGISTER"), "401 Unauthorized", challenge(kChallenges[0]));
    const Sent answer = expect("REGISTER");
    const std::string ours = parse_name_addr(answer.message.header_or("Contact", "")).value().uri;
    std::string headers = contacts;
    if (const size_t at = headers.find("OURS"); at != std::string::npos) {
      headers.replace(at, 4, ours);
    }
    reply(answer, "200 OK", headers);
  };
  for (const char* contacts :
       {"", "Expires: 3240\r\n", "Contact: <sip:other@10.46.0.10:1234>;expires=3240\r\n",
        "Contact: <OURS>\r\n", "Contact: <OURS>;expires=never\r\n",
        "Contact: <OURS>;expires=0\r\n"}) {
    respond(contacts);
    EXPECT_TRUE(contains(event("registration_failed").value_or(""), "not among the bindings"))
        << contacts;
    EXPECT_TRUE(network_.sas.empty()) << contacts;
  }
  respond("Contact: <sip:other@10.46.0.10:1234>;expires=9, <OURS>;expires=100\r\n");
  EXPECT_TRUE(contains(event("registered").value_or(""), R"("expires":100,)"));
  respond("Expires: 200\r\nContact: <OURS>\r\n");
  EXPECT_TRUE(contains(event("registered").value_or(""), R"("expires":200,)"));
}

// The registrar has lost the binding: the UE is not registered any more.
TEST_F(RegistrationTest, ARenewalThatLosesTheBindingStartsOver) {
  register_ue();
  execute("register");
  reply(expect("REGISTER"), "200 OK", "Contact: <sip:other@10.46.0.10:1234>;expires=9\r\n");
  EXPECT_TRUE(event("registration_failed"));
  EXPECT_TRUE(network_.sas.empty());
  EXPECT_EQ(expect("REGISTER").flow.local_port, 5060);
}

TEST_F(RegistrationTest, ADeregistrationHasToRemoveTheBinding) {
  register_ue();
  execute("deregister");
  const Sent request = expect("REGISTER");
  const std::string ours = parse_name_addr(request.message.header_or("Contact", "")).value().uri;
  reply(request, "200 OK", "Contact: <" + ours + ">;expires=3000\r\n");
  EXPECT_TRUE(contains(event("registration_failed").value_or(""), "still there"));
  EXPECT_EQ(network_.sas.size(), 1U);
}

// ims.md 6.7, "Korumasız REGISTER, eski nonce".
TEST_F(RegistrationTest, CanSendAnOldNonceWithoutProtection) {
  register_ue();
  execute("register initial nonce=reuse");
  const Sent request = expect("REGISTER");
  EXPECT_EQ(request.flow.local_port, 5060);
  EXPECT_EQ(parameter(authorization(request.message), "nonce"), kChallenges[0].nonce);
  EXPECT_EQ(parameter(authorization(request.message), "nc"), "00000002");
}

TEST_F(RegistrationTest, DeregistersWithAuthentication) {
  register_ue();
  execute("deregister");
  const Sent request = expect("REGISTER");
  EXPECT_EQ(request.message.header_or("Expires", ""), "0");
  EXPECT_TRUE(contains(request.message.header_or("Contact", ""), ";expires=0"));
  EXPECT_NE(request.flow.local_port, 5060);
  reply(request, "401 Unauthorized", challenge(kChallenges[1], 1));
  const Sent answer = expect("REGISTER");
  EXPECT_EQ(answer.message.header_or("Expires", ""), "0");
  reply(answer, "200 OK");
  EXPECT_TRUE(event("deregistered"));
  EXPECT_TRUE(network_.sas.empty());
  EXPECT_TRUE(network_.guarded_ports.empty());
  EXPECT_EQ(network_.open_ports, std::set<uint16_t>{5060});
  EXPECT_FALSE(client_->execute("call sip:b@ims.test"));
  EXPECT_FALSE(client_->execute("deregister"));
}

TEST_F(RegistrationTest, ExpiresWithoutARenewal) {
  config_.renew = false;
  start();
  execute("register");
  authenticate(0, 60);
  network_.advance(seconds(89));
  EXPECT_EQ(network_.sas.size(), 1U);
  network_.advance(seconds(1));
  EXPECT_TRUE(event("registration_expired"));
  EXPECT_TRUE(network_.sas.empty());
  expect_silence();
}

TEST_F(RegistrationTest, RunsOneAtATime) {
  execute("register");
  EXPECT_FALSE(client_->execute("register"));
}

// Six offers, as phones send them, do not fit into a datagram (RFC 3261, 18.1.1; ims.md 5.2).
TEST_F(RegistrationTest, SendsALongRegisterOverTcp) {
  config_.transport = TransportChoice::automatic;
  start();
  execute("register");
  EXPECT_EQ(expect("REGISTER").flow.protocol, Protocol::udp);
  config_.offers.clear();
  for (const char* alg : {"hmac-md5-96", "hmac-sha-1-96"}) {
    for (const char* ealg : {"des-ede3-cbc", "aes-cbc", "null"}) {
      config_.offers.push_back({alg, ealg});
    }
  }
  start();
  execute("register");
  const Sent request = expect("REGISTER");
  EXPECT_EQ(request.flow.protocol, Protocol::tcp);
  EXPECT_GT(request.message.to_string().size(), 1300U);
  EXPECT_TRUE(contains(request.message.header_or("Via", ""), "SIP/2.0/TCP"));
  // The rest runs over the connection from the client port.
  reply(request, "401 Unauthorized", challenge(kChallenges[0]));
  const Sent answer = expect("REGISTER");
  EXPECT_EQ(answer.flow, (Flow{.protocol = Protocol::tcp,
                               .local_port = network_.sas.at(0).sa.ue.port_c,
                               .remote_port = 6100}));
  reply(answer, "200 OK", accepted(answer));
  EXPECT_TRUE(event("registered"));
}

}  // namespace
}  // namespace gstack::ims_client
