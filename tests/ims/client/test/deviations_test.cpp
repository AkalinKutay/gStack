// What the client makes of a network that leaves the standard. The network here is Kamailio's as
// measured for ims.md 6.4 and 6.7: the strict client behaves like a phone that knows only the
// standard, the tolerant one goes on, and both say what they saw.
#include "tests/ims/client/deviations.h"

#include <fmt/format.h>
#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "tests/ims/client/test/fake_network.h"

namespace gstack::ims_client {
namespace {

bool contains(const std::string& text, std::string_view part) {
  return text.find(part) != std::string::npos;
}

std::string reported(std::string_view kind, bool tolerated) {
  return fmt::format(R"("event":"deviation","kind":"{}","tolerated":{})", kind, tolerated);
}

constexpr std::string_view kAnswer =
    "v=0\r\nc=IN IP4 10.46.0.11\r\nm=audio 50000 RTP/AVP 96\r\na=rtpmap:96 EVS/16000/1\r\n";

class DeviationsTest : public ClientTest {
 protected:
  DeviationsTest() {
    config_.subscribe = false;
    config_.answer = false;
  }

  // A registered client that tolerates these.
  void begin(std::vector<Deviation> tolerated) {
    config_.tolerate = std::move(tolerated);
    start();
    network_.sas.clear();
    register_ue();
    events_.clear();
  }

  // The events so far as text.
  std::string events() {
    std::string text;
    for (const auto& [name, line] : std::exchange(events_, {})) text += line + "\n";
    return text;
  }

  // Sends the answer to the challenge of a renewal, i.e. opens the time in which both sets exist.
  Sent renew_until_answer(uint16_t server_port = 6100) {
    execute("register");
    reply(expect("REGISTER"), "401 Unauthorized", challenge(kChallenges[1], 1, server_port));
    return expect("REGISTER");
  }

  static std::string request(std::string_view method, std::string_view via, int number) {
    return fmt::format(
        "{0} sip:a@10.46.0.10 SIP/2.0\r\nVia: SIP/2.0/UDP {1};branch=z9hG4bK{2}\r\n"
        "From: <sip:b@ims.test>;tag=1\r\nTo: <sip:a@ims.test>\r\nCall-ID: m{2}\r\n"
        "CSeq: 1 {0}\r\n\r\n",
        method, via, number);
  }

  Sent invite_{{}, SipMessage::request("x", "x")};
  // Calls and gets a 200 with this Record-Route.
  void call(const std::string& record_route) {
    execute("call sip:b@ims.test preconditions=off");
    invite_ = expect("INVITE");
    reply(invite_, "200 OK",
          "To: <sip:b@ims.test>;tag=b\r\nContact: <sip:u2@10.46.0.11:5070>\r\n" + record_route,
          std::string(kAnswer));
  }
};

// TS 33.203, 7.4.1a: before the 200 the new SAs carry nothing but the REGISTER.
TEST_F(DeviationsTest, TrafficOverTheNewAssociationsBeforeThe200) {
  for (const bool tolerated : {false, true}) {
    begin(tolerated ? std::vector{Deviation::traffic_on_new_sa} : std::vector<Deviation>{});
    const Sent answer = renew_until_answer();
    execute("call sip:b@ims.test");
    const Sent invite = expect("INVITE");
    events_.clear();
    ASSERT_EQ(network_.sas.size(), 2U);

    deliver(request("MESSAGE", "10.46.0.1:6100", 1), protected_flow());
    const std::string on_request = events();
    EXPECT_TRUE(contains(on_request, reported("traffic_on_new_sa", tolerated))) << on_request;
    EXPECT_EQ(contains(on_request, R"("event":"discarded")"), !tolerated);
    EXPECT_EQ(contains(on_request, R"("event":"message")"), tolerated);
    if (tolerated) {  // over the SAs of the request
      EXPECT_EQ(expect("200").flow.local_port, network_.sas[1].sa.ue.port_c);
    }
    expect_silence();

    reply_over(protected_flow(), invite, "180 Ringing", "To: <sip:b@ims.test>;tag=b\r\n");
    EXPECT_EQ(contains(events(), R"("event":"ringing")"), tolerated);

    // It never disturbs the registration, and the old SAs are not touched by it.
    EXPECT_EQ(network_.sas.size(), 2U);
    reply(answer, "200 OK", accepted(answer));
    EXPECT_TRUE(contains(events(), R"("event":"registered")"));
    deliver(request("MESSAGE", "10.46.0.1:6100", 2), protected_flow());
    expect("200");
    EXPECT_FALSE(contains(events(), "deviation"));
  }
}

// The first registration has no other set, and the same rule.
TEST_F(DeviationsTest, TrafficBeforeTheFirstRegistrationIsComplete) {
  execute("register");
  reply(expect("REGISTER"), "401 Unauthorized", challenge(kChallenges[0]));
  expect("REGISTER");
  deliver(request("MESSAGE", "10.46.0.1:6100", 1), protected_flow());
  EXPECT_TRUE(contains(events(), reported("traffic_on_new_sa", false)));
  expect_silence();
}

// TS 33.203, 7.4.1a: "the old SAs shall be used to protect the failure messages".
TEST_F(DeviationsTest, ARefusedRenewalOverTheNewAssociations) {
  config_.renew = false;
  begin({});
  Sent answer = renew_until_answer();
  events_.clear();
  reply(answer, "403 Forbidden");
  std::string seen = events();
  EXPECT_TRUE(contains(seen, reported("failure_on_new_sa", false))) << seen;
  EXPECT_TRUE(contains(seen, R"("event":"discarded")"));
  EXPECT_EQ(network_.sas.size(), 2U);  // still waiting
  reply_over(protected_flow(network_.sas[0].sa), answer, "403 Forbidden");
  seen = events();
  EXPECT_TRUE(contains(seen, R"("event":"registration_failed","status":403)")) << seen;
  EXPECT_FALSE(contains(seen, "deviation"));
  EXPECT_EQ(network_.sas.size(), 1U);

  begin({Deviation::failure_on_new_sa});
  answer = renew_until_answer();
  events_.clear();
  reply(answer, "403 Forbidden");
  seen = events();
  EXPECT_TRUE(contains(seen, reported("failure_on_new_sa", true))) << seen;
  EXPECT_TRUE(contains(seen, R"("event":"registration_failed","status":403)"));
}

// 7.4.1a: if the registration began without protection, the new SAs carry the refusal although old
// ones are still there.
TEST_F(DeviationsTest, ARefusedInitialRegistrationComesOverTheNewAssociations) {
  config_.renew = false;
  begin({});
  execute("register initial");
  reply(expect("REGISTER"), "401 Unauthorized", challenge(kChallenges[1], 1));
  const Sent answer = expect("REGISTER");
  events_.clear();
  reply_over(protected_flow(network_.sas[0].sa), answer, "403 Forbidden");
  EXPECT_TRUE(contains(events(), "wrong security association for REGISTER"));
  reply(answer, "403 Forbidden");
  const std::string seen = events();
  EXPECT_TRUE(contains(seen, R"("event":"registration_failed","status":403)")) << seen;
  EXPECT_FALSE(contains(seen, "deviation"));
  EXPECT_EQ(network_.sas.size(), 1U);
}

// The 200 has no such choice, and over TCP the answer comes on the connection of the request
// (TS 24.229, 5.2.2.2, NOTE 3).
TEST_F(DeviationsTest, OtherAnswersToARenewal) {
  begin({Deviation::failure_on_new_sa, Deviation::traffic_on_new_sa});
  const Sent answer = renew_until_answer();
  events_.clear();
  reply_over(protected_flow(network_.sas[0].sa), answer, "200 OK", accepted(answer));
  EXPECT_TRUE(contains(events(), "wrong security association for REGISTER"));

  config_.transport = TransportChoice::tcp;
  config_.renew = false;
  begin({});
  const Sent over_tcp = renew_until_answer();
  events_.clear();
  reply_over(over_tcp.flow, over_tcp, "403 Forbidden");
  const std::string seen = events();
  EXPECT_TRUE(contains(seen, R"("event":"registration_failed","status":403)")) << seen;
  EXPECT_FALSE(contains(seen, "deviation"));
}

// TS 33.203, 7.4.0: port_ps stays the same in a renewal. The strict phone gives the renewal up and
// registers from the start, where any port is right.
TEST_F(DeviationsTest, ARenewalWithAnotherServerPort) {
  begin({});
  execute("register");
  reply(expect("REGISTER"), "401 Unauthorized", challenge(kChallenges[1], 1, 6101));
  std::string seen = events();
  EXPECT_TRUE(contains(seen, reported("server_port_change", false))) << seen;
  EXPECT_TRUE(contains(seen, R"("event":"registration_failed","status":401)"));
  EXPECT_EQ(network_.sas.size(), 1U);
  const Sent initial = expect("REGISTER");
  EXPECT_EQ(initial.flow, (Flow{.local_port = 5060, .remote_port = 5060}));
  reply(initial, "401 Unauthorized", challenge(kChallenges[2], 2, 6102));
  const Sent answer = expect("REGISTER");
  EXPECT_EQ(answer.flow.remote_port, 6102);
  reply(answer, "200 OK", accepted(answer));
  seen = events();
  EXPECT_TRUE(contains(seen, R"("event":"registered")"));
  EXPECT_FALSE(contains(seen, "deviation"));

  begin({Deviation::server_port_change});
  const Sent renewed = renew_until_answer(6101);
  EXPECT_TRUE(contains(events(), reported("server_port_change", true)));
  EXPECT_EQ(renewed.flow.remote_port, 6101);
  reply(renewed, "200 OK", accepted(renewed));
  execute("call sip:b@ims.test");
  EXPECT_EQ(expect("INVITE").flow.remote_port, 6101);
}

TEST_F(DeviationsTest, ADeregistrationThatChangesTheServerPortDoesNotRegisterAgain) {
  begin({});
  execute("deregister");
  reply(expect("REGISTER"), "401 Unauthorized", challenge(kChallenges[1], 1, 6101));
  EXPECT_TRUE(contains(events(), "registration_failed"));
  expect_silence();
}

// A call from before the renewal has the old port_ps in its route.
TEST_F(DeviationsTest, ACallSurvivesTheChangeOfTheServerPort) {
  begin({Deviation::server_port_change});
  call("Record-Route: <sip:10.46.0.1:6100;lr>\r\n");
  EXPECT_EQ(expect("ACK").flow.remote_port, 6100);
  const Sent renewed = renew_until_answer(6101);
  reply(renewed, "200 OK", accepted(renewed));
  events_.clear();
  execute("hangup");
  const Sent bye = expect("BYE");
  EXPECT_EQ(bye.flow.remote_port, 6101);
  EXPECT_EQ(bye.message.header_or("Route", ""), "<sip:10.46.0.1:6100;lr>");
  EXPECT_TRUE(contains(events(), reported("server_port_change", true)));
}

// TS 24.229, 5.2.6.4.3, step 6: the Via names port_ps. Kamailio names port_pc, 7777 and the other
// address nobody.
TEST_F(DeviationsTest, ARequestWithAnotherPortInItsVia) {
  int number = 0;
  for (const char* via : {"10.46.0.1:5100", "10.46.0.1", "10.46.0.1:7777", "192.0.2.9:6100"}) {
    begin({});
    deliver(request("MESSAGE", via, ++number), protected_flow());
    std::string seen = events();
    EXPECT_TRUE(contains(seen, reported("via_port", false))) << via << "\n" << seen;
    expect_silence();  // there is no SA to where the answer belongs

    begin({Deviation::via_port});
    deliver(request("MESSAGE", via, ++number), protected_flow());
    seen = events();
    EXPECT_TRUE(contains(seen, reported("via_port", true))) << via << "\n" << seen;
    EXPECT_EQ(expect("200").flow, protected_flow());  // back to the port it came from
  }

  // A connection leads back in any case.
  begin({});
  Flow connection = protected_flow();
  connection.protocol = Protocol::tcp;
  deliver(request("MESSAGE", "10.46.0.1:5100", ++number), connection);
  EXPECT_TRUE(contains(events(), reported("via_port", false)));
  EXPECT_EQ(expect("200").flow, connection);
}

// TS 24.229, 5.2.6.3.4, step 4: our first hop is the P-CSCF at port_ps.
TEST_F(DeviationsTest, ACallWhoseRouteDoesNotLeadToTheServerPort) {
  for (const char* record_route :
       {"Record-Route: <sip:127.0.0.1:5061;lr>\r\n", "Record-Route: <sip:10.46.0.1:5100;lr>\r\n",
        "Record-Route: <sip:10.46.0.1;lr>\r\n", "Record-Route: <sip:[::1]:6100;lr>\r\n",
        "Record-Route: nonsense\r\n", ""}) {
    begin({});
    call(record_route);
    std::string seen = events();
    EXPECT_TRUE(contains(seen, reported("route", false))) << record_route << "\n" << seen;
    expect_silence();  // the ACK has no way
    execute("hangup");
    expect_silence();
    network_.advance(std::chrono::milliseconds(0));
    EXPECT_TRUE(contains(events(), R"("event":"ended")")) << record_route;

    begin({Deviation::route});
    call(record_route);
    seen = events();
    EXPECT_TRUE(contains(seen, reported("route", true))) << record_route << "\n" << seen;
    const SaSet& sa = network_.sas.back().sa;
    EXPECT_EQ(expect("ACK").flow, (Flow{.local_port = sa.ue.port_c, .remote_port = 6100}));
  }
  for (const char* record_route : {"Record-Route: <sip:10.46.0.1:6100;lr>\r\n",
                                   "Record-Route: <sip:p.ims.test:6100;lr>\r\n"}) {
    begin({});
    call(record_route);
    expect("ACK");
    EXPECT_FALSE(contains(events(), "deviation")) << record_route;
  }
}

// RFC 3261, 19.1.1: the hop also names the transport. Kamailio does so after an INVITE over TCP.
TEST_F(DeviationsTest, TheRouteMayAskForTcp) {
  for (const auto choice : {TransportChoice::automatic, TransportChoice::udp}) {
    config_.transport = choice;
    begin({});
    call("Record-Route: <sip:10.46.0.1:6100;transport=tcp;r2=on;lr=on>\r\n");
    EXPECT_EQ(expect("ACK").flow.protocol,
              choice == TransportChoice::udp ? Protocol::udp : Protocol::tcp);
    EXPECT_FALSE(contains(events(), "deviation"));
  }
}

// Without IPsec the P-CSCF may ask for requests on any port (TS 24.229, 5.2.6.3.4, step 5).
TEST_F(DeviationsTest, WithoutIpsecTheRouteChoosesThePort) {
  config_.security = SecurityMode::none;
  start();
  execute("register");
  const Sent request = expect("REGISTER");
  reply(request, "200 OK", accepted(request));
  call("Record-Route: <sip:10.46.0.1:5066;lr>\r\n");
  EXPECT_EQ(expect("ACK").flow, (Flow{.local_port = 5060, .remote_port = 5066}));
  EXPECT_FALSE(contains(events(), "deviation"));
}

// TS 33.203, 7.1: with UDP the UE receives on port_us only. No known network does it differently,
// so there is no way to allow it.
TEST_F(DeviationsTest, DatagramsToTheClientPortAreAlwaysDiscarded) {
  std::vector<Deviation> all;
  for (const auto& [name, deviation] : deviation_names()) all.push_back(deviation);
  begin(all);
  const SaSet& sa = network_.sas.back().sa;
  const Flow wrong{.local_port = sa.ue.port_c, .remote_port = sa.pcscf.port_s};
  deliver(request("MESSAGE", "10.46.0.1:6100", 1), wrong);
  EXPECT_TRUE(contains(events(), "UDP message on the protected client port"));
  execute("call sip:b@ims.test");
  const Sent invite = expect("INVITE");
  events_.clear();
  reply_over(wrong, invite, "180 Ringing", "To: <sip:b@ims.test>;tag=b\r\n");
  EXPECT_TRUE(contains(events(), "UDP message on the protected client port"));
  expect_silence();
}

}  // namespace
}  // namespace gstack::ims_client
