#include "tests/ims/client/reg_event.h"

#include <fmt/format.h>
#include <gtest/gtest.h>

#include <chrono>
#include <string>

#include "tests/ims/client/test/fake_network.h"

namespace gstack::ims_client {
namespace {

using std::chrono::seconds;

// RFC 3680, 5.2 and 7, shortened, with a namespace prefix and a comment added.
constexpr std::string_view kDocument = R"(<?xml version="1.0"?>
<!-- <registration aor="no"> -->
<r:reginfo xmlns:r="urn:ietf:params:xml:ns:reginfo" version="1" state="partial">
  <r:registration aor="sip:joe@example.com" id="a7" state='active'>
    <r:contact id="76" state="active" event="registered" duration-registered="7322" q="0.8">
      <r:uri>sip:joe@pc34.example.com;x=1&amp;2</r:uri>
      <r:display-name>a &lt; b</r:display-name>
    </r:contact>
    <r:contact id="77" state="terminated" event="expired" note="a>b">
      <r:uri> sip:joe@pc35.example.com </r:uri>
    </r:contact>
  </r:registration>
  <r:registration aor="sip:none@example.com" id="a8" state="init"/>
</r:reginfo>)";

TEST(RegInfoDocument, ReadsTheExampleOfRfc3680) {
  const Result<RegInfo> info = parse_reg_info(kDocument);
  ASSERT_TRUE(info) << info.error().message;
  ASSERT_EQ(info.value().records.size(), 2U);
  const RegInfo::Record& joe = info.value().records[0];
  EXPECT_EQ(joe.aor, "sip:joe@example.com");
  EXPECT_EQ(joe.state, "active");
  ASSERT_EQ(joe.contacts.size(), 2U);
  EXPECT_EQ(joe.contacts[0].uri, "sip:joe@pc34.example.com;x=1&2");
  EXPECT_EQ(joe.contacts[0].event, "registered");
  EXPECT_EQ(joe.contacts[1].uri, "sip:joe@pc35.example.com");
  EXPECT_EQ(joe.contacts[1].state, "terminated");
  EXPECT_EQ(info.value().records[1].state, "init");
}

// A registration that begins inside a contact ended the program once.
TEST(RegInfoDocument, SurvivesElementsInTheWrongPlace) {
  const Result<RegInfo> info = parse_reg_info(
      "<reginfo version=\"0\" state=\"full\"><registration aor=\"a\" id=\"1\" state=\"active\">"
      "<contact id=\"2\" state=\"active\" event=\"registered\">"
      "<registration aor=\"b\" id=\"3\" state=\"active\"><uri>sip:a@b</uri></reginfo>");
  ASSERT_TRUE(info);
  ASSERT_EQ(info.value().records.size(), 2U);
  EXPECT_TRUE(info.value().records[1].contacts.empty());
  EXPECT_TRUE(parse_reg_info("<reginfo version=\"0\" state=\"full\"></uri><contact/></reginfo>"));
}

// RFC 3680, 5.1: these attributes "MUST be present".
TEST(RegInfoDocument, NeedsItsAttributes) {
  const std::string complete =
      "<reginfo version=\"0\" state=\"full\"><registration aor=\"a\" id=\"1\" state=\"active\">"
      "<contact id=\"2\" state=\"active\" event=\"registered\"><uri>x</uri></contact>"
      "</registration></reginfo>";
  EXPECT_TRUE(parse_reg_info(complete));
  for (const std::string_view attribute : {"version=\"0\"", "state=\"full\"", "aor=\"a\"",
                                           "id=\"1\"", "id=\"2\"", "event=\"registered\""}) {
    std::string without = complete;
    without.erase(without.find(attribute), attribute.size());
    EXPECT_FALSE(parse_reg_info(without)) << attribute;
  }
  std::string wrong = complete;
  wrong.replace(wrong.find("full"), 4, "some");
  EXPECT_FALSE(parse_reg_info(wrong));
}

// RFC 3680, 5.2, step by step.
TEST(RegStateTable, FollowsTheVersions) {
  using Outcome = RegState::Outcome;
  const auto document = [](uint32_t version, bool full, std::vector<RegInfo::Record> records) {
    return RegInfo{.version = version, .full = full, .records = std::move(records)};
  };
  const auto record = [](const std::string& id, std::string state, std::string contact_state) {
    return RegInfo::Record{.id = id,
                           .aor = "sip:" + id,
                           .state = std::move(state),
                           .contacts = {{.id = "c" + id,
                                         .uri = "sip:me@h",
                                         .state = std::move(contact_state),
                                         .event = "deactivated"}}};
  };
  RegState state;
  EXPECT_EQ(state.apply(document(
                7, true, {record("1", "active", "active"), record("2", "active", "active")})),
            Outcome::applied);
  EXPECT_FALSE(state.ended_for("sip:me@h").ended);
  // Only what changed: the other registration is still there.
  EXPECT_EQ(state.apply(document(8, false, {record("1", "active", "terminated")})),
            Outcome::applied);
  EXPECT_FALSE(state.ended_for("sip:me@h").ended);
  EXPECT_EQ(state.apply(document(8, false, {record("2", "active", "terminated")})), Outcome::stale);
  EXPECT_FALSE(state.ended_for("sip:me@h").ended);
  EXPECT_EQ(state.apply(document(9, false, {record("2", "terminated", "terminated")})),
            Outcome::applied);
  EXPECT_TRUE(state.ended_for("sip:me@h").ended);
  EXPECT_TRUE(state.ended_for("sip:me@h").register_again);
  EXPECT_EQ(state.apply(document(11, false, {})), Outcome::incomplete);
  EXPECT_EQ(state.apply(document(20, true, {record("1", "active", "active")})), Outcome::applied);
  EXPECT_FALSE(state.ended_for("sip:me@h").ended);
}

// Before a full document nothing is known about the other registrations.
TEST(RegStateTable, APartialDocumentAloneEndsNothing) {
  RegState state;
  const RegInfo partial{
      .version = 3,
      .full = false,
      .records = {{.id = "1", .aor = "a", .state = "terminated", .contacts = {}}}};
  EXPECT_EQ(state.apply(partial), RegState::Outcome::incomplete);
  EXPECT_FALSE(state.ended_for("sip:me@h").ended);
}

TEST(RegInfoDocument, RefusesAnythingElse) {
  EXPECT_FALSE(parse_reg_info(""));
  EXPECT_FALSE(parse_reg_info("<other/>"));
  EXPECT_FALSE(parse_reg_info("<reginfo><registration aor=\"a"));
  EXPECT_FALSE(parse_reg_info("<!-- open"));
}

class SubscriptionTest : public ClientTest {
 protected:
  // Registers and lets the subscription through.
  void subscribe() {
    execute("register");
    reply(expect("REGISTER"), "401 Unauthorized", challenge(kChallenges[0]));
    const Sent answer = expect("REGISTER");
    contact_ = parse_name_addr(answer.message.header_or("Contact", "")).value().uri;
    reply(answer, "200 OK", accepted(answer));
    request_ = expect("SUBSCRIBE");
  }

  // As the P-CSCF passes it on (TS 24.229, 5.2.6.3.4).
  void accept(int expires) {
    reply(request_, "200 OK",
          fmt::format("Expires: {}\r\nContact: <sip:127.0.0.1:5062>\r\n"
                      "Record-Route: <sip:10.46.0.1:6100;lr>\r\n",
                      expires));
  }

  // A NOTIFY in the dialog of the subscription; reply() gives the network the tag "net".
  void notify(const std::string& body, int cseq, const std::string& state = "active;expires=3240",
              std::string_view package = "reg") {
    deliver(fmt::format("NOTIFY {} SIP/2.0\r\n"
                        "Via: SIP/2.0/UDP 10.46.0.1:6100;branch=z9hG4bKn{}\r\n"
                        "From: <sip:+447700900123@ims.test>;tag=net\r\nTo: {}\r\nCall-ID: {}\r\n"
                        "CSeq: {} NOTIFY\r\nRecord-Route: <sip:10.46.0.1:6100;lr>\r\n"
                        "Contact: <sip:127.0.0.1:5062>\r\nEvent: {}\r\n"
                        "Subscription-State: {}\r\nContent-Type: application/reginfo+xml\r\n"
                        "Content-Length: {}\r\n\r\n{}",
                        contact_, cseq, request_.message.header_or("From", ""),
                        request_.message.header_or("Call-ID", ""), cseq, package, state,
                        body.size(), body),
            protected_flow());
  }

  std::string document(std::string_view state, std::string_view contact_state,
                       std::string_view event, int version = 0) const {
    return fmt::format(
        "<reginfo version=\"{}\" state=\"full\"><registration aor=\"sip:+447700900123@ims.test\" "
        "id=\"1\" state=\"{}\"><contact id=\"2\" state=\"{}\" event=\"{}\"><uri>{}</uri>"
        "</contact></registration></reginfo>",
        version, state, contact_state, event, contact_);
  }

  // One of two identities in a partial document.
  std::string change(std::string_view id, int version) const {
    return fmt::format(
        "<reginfo version=\"{0}\" state=\"partial\"><registration aor=\"tel:{1}\" id=\"{1}\" "
        "state=\"terminated\"><contact id=\"c{1}\" state=\"terminated\" event=\"unregistered\">"
        "<uri>{2}</uri></contact></registration></reginfo>",
        version, id, contact_);
  }

  std::string contact_;
  Sent request_{{}, SipMessage::request("x", "x")};
};

TEST_F(SubscriptionTest, AnswersAndReportsTheState) {
  subscribe();
  accept(3240);
  EXPECT_FALSE(event("subscribed"));  // the NOTIFY makes the subscription (RFC 6665, 4.1.2.4)
  notify(document("active", "active", "registered"), 1);
  expect("200");
  EXPECT_EQ(events_.front().first, "subscribed");
  const auto state = event("reg_state");
  ASSERT_TRUE(state);
  EXPECT_NE(state->find(R"("aor":"sip:+447700900123@ims.test","state":"active")"),
            std::string::npos);
}

// RFC 6665, 4.4.1: the NOTIFY may be faster than the 200, and then makes the dialog.
TEST_F(SubscriptionTest, TheNotifyMayComeFirst) {
  subscribe();
  notify(document("active", "active", "registered"), 1);
  expect("200");
  reply(request_, "200 OK",
        "Expires: 3240\r\nTo: " + request_.message.header_or("To", "") + ";tag=other\r\n");
  // TS 24.229, 5.1.1.3: 600 s before the end, in the dialog. The registration is renewed first.
  network_.advance(seconds(2640));
  expect("REGISTER");
  const Sent refresh = expect("SUBSCRIBE");
  EXPECT_EQ(refresh.message.header_or("Call-ID", ""), request_.message.header_or("Call-ID", "x"));
  EXPECT_EQ(tag_of(refresh.message.header_or("To", "")), "net");
  EXPECT_EQ(refresh.message.uri(), "sip:127.0.0.1:5062");
  EXPECT_EQ(refresh.message.headers("Route"), std::vector<std::string>{"<sip:10.46.0.1:6100;lr>"});
  EXPECT_EQ(refresh.message.cseq()->number, request_.message.cseq()->number + 1);
}

TEST_F(SubscriptionTest, ANotifyIsEnoughToConfirmIt) {
  subscribe();
  notify(document("active", "active", "registered"), 1);
  expect("200");
  EXPECT_TRUE(event("subscribed"));
  network_.sent.clear();
  network_.advance(seconds(128));  // the 200 to SUBSCRIBE never comes
  notify(document("active", "active", "registered", 1), 2);
  EXPECT_EQ(network_.sent.back().message.status(), 200);
}

// TS 24.229, 5.1.1.7. The RTR of ims.md 2.6 ends here.
TEST_F(SubscriptionTest, TheNetworkCanEndTheRegistration) {
  subscribe();
  accept(3240);
  notify(document("terminated", "terminated", "rejected"), 1, "terminated");
  expect("200");
  EXPECT_EQ(network_.sas.size(), 1U);  // the 200 may have to be repeated
  network_.advance(config_.timers.t1);
  EXPECT_TRUE(event("deregistered"));
  EXPECT_TRUE(network_.sas.empty());
  expect_silence();
}

TEST_F(SubscriptionTest, DeactivatedMeansRegisterAgain) {
  subscribe();
  accept(3240);
  notify(document("active", "terminated", "deactivated"), 1);
  expect("200");
  network_.advance(config_.timers.t1);
  EXPECT_EQ(expect("REGISTER").flow.local_port, 5060);
}

// The old renewal never gets an answer; its end must not hit the registration after it.
TEST_F(SubscriptionTest, AnAbandonedRenewalDoesNotDisturbTheNextOne) {
  subscribe();
  accept(3240);
  execute("register");
  expect("REGISTER");
  notify(document("active", "terminated", "deactivated"), 1);
  expect("200");
  network_.advance(config_.timers.t1);
  expect("REGISTER");  // the renewal again, at the moment that ends it
  const Sent initial = expect("REGISTER");
  EXPECT_EQ(initial.flow.local_port, 5060);
  reply(initial, "401 Unauthorized", challenge(kChallenges[1], 1));
  const Sent answer = expect("REGISTER");
  network_.advance(seconds(1));
  EXPECT_FALSE(event("registration_failed"));
  reply(answer, "200 OK", accepted(answer));
  EXPECT_TRUE(event("registered"));
}

TEST_F(SubscriptionTest, AnotherContactDoesNotMatter) {
  subscribe();
  accept(3240);
  std::string other = document("active", "terminated", "unregistered");
  other.replace(other.find(contact_), contact_.size(), "sip:old@10.46.0.10:5070");
  notify(other, 1);
  expect("200");
  network_.advance(seconds(10));
  EXPECT_FALSE(event("deregistered"));
  EXPECT_EQ(network_.sas.size(), 1U);
}

// RFC 3680, 5.2: a partial document names only what changed. The end of one identity is not the end
// of the registration.
TEST_F(SubscriptionTest, APartialDocumentDoesNotEndTheOtherIdentities) {
  subscribe();
  accept(3240);
  notify(document("active", "active", "registered"), 1);
  expect("200");
  notify(change("+447700900123", 1), 2);
  expect("200");
  network_.advance(seconds(10));
  EXPECT_FALSE(event("deregistered"));
  EXPECT_EQ(network_.sas.size(), 1U);
  notify(change("1", 2), 3);  // the last one
  expect("200");
  network_.advance(config_.timers.t1);
  EXPECT_TRUE(event("deregistered"));
  EXPECT_TRUE(network_.sas.empty());
}

// RFC 3680, 5.2: after a gap a refresh asks for the full state; an old document is ignored.
TEST_F(SubscriptionTest, AsksForTheFullStateAfterAGap) {
  subscribe();
  accept(3240);
  notify(document("active", "active", "registered"), 1);
  expect("200");
  events_.clear();
  notify(change("9", 2), 2);
  expect("200");
  EXPECT_EQ(expect("SUBSCRIBE").message.header_or("Call-ID", ""),
            request_.message.header_or("Call-ID", "x"));
  EXPECT_TRUE(event("notify_missed"));
  notify(document("terminated", "terminated", "rejected", 1), 3);
  expect("200");
  EXPECT_NE(event("notify_invalid").value_or("").find("version is not newer"), std::string::npos);
  network_.advance(seconds(1));
  EXPECT_EQ(network_.sas.size(), 1U);
}

// RFC 6665, 4.1.2.4: without a NOTIFY within timer N, 64 * T1, there is no subscription.
TEST_F(SubscriptionTest, A200WithoutANotifyIsNoSubscription) {
  subscribe();
  accept(3240);
  network_.advance(seconds(127));
  EXPECT_TRUE(events_.empty() || events_.back().first == "registered");
  network_.advance(seconds(1));
  EXPECT_NE(line_of("subscription_failed").find(R"("refresh":false,"reason":"no NOTIFY")"),
            std::string::npos);
  notify(document("active", "active", "registered"), 1);
  expect("481");
  expect_silence();
}

// 4.1.2.2: the same for a refresh; TS 24.229, 5.1.1.3 then starts a new subscription.
TEST_F(SubscriptionTest, ARefreshWithoutANotifyStartsANewSubscription) {
  config_.renew = false;
  start();
  subscribe();
  notify(document("active", "active", "registered"), 1, "active;expires=1000");
  expect("200");
  accept(1000);
  network_.advance(seconds(500));
  const Sent refresh = expect("SUBSCRIBE");
  reply(refresh, "200 OK", "Expires: 1000\r\n");
  events_.clear();
  network_.advance(seconds(128));
  EXPECT_NE(line_of("subscription_failed").find(R"("refresh":true,"reason":"no NOTIFY")"),
            std::string::npos);
  EXPECT_NE(expect("SUBSCRIBE").message.header_or("Call-ID", ""),
            refresh.message.header_or("Call-ID", ""));
}

// RFC 6665, 4.1.3: another package is refused, and is no NOTIFY of this subscription.
TEST_F(SubscriptionTest, RefusesAnotherEventPackage) {
  subscribe();
  accept(3240);
  for (const char* package : {"presence", "regx", "reg.winfo"}) {
    notify(document("terminated", "terminated", "rejected"), 1, "active", package);
    expect("489");
  }
  EXPECT_FALSE(event("subscribed"));
  EXPECT_EQ(network_.sas.size(), 1U);
  notify(document("active", "active", "registered"), 2, "active;expires=3240", "reg;id=1");
  expect("200");
  EXPECT_TRUE(event("subscribed"));
}

// RFC 6665, 4.1.2.3: the last NOTIFY may come without a document.
TEST_F(SubscriptionTest, EndsWithAnEmptyLastNotify) {
  subscribe();
  accept(3240);
  notify("", 1, "terminated;reason=timeout");
  expect("200");
  EXPECT_TRUE(event("subscription_ended"));
  notify(document("active", "active", "registered"), 2);
  expect("481");
}

TEST_F(SubscriptionTest, StartsAgainWhenTheNetworkForgotIt) {
  subscribe();
  accept(100);
  notify(document("active", "active", "registered"), 1, "active");
  expect("200");
  network_.advance(seconds(50));
  const Sent refresh = expect("SUBSCRIBE");
  reply(refresh, "481 Subscription does not exist");
  EXPECT_NE(expect("SUBSCRIBE").message.header_or("Call-ID", ""),
            request_.message.header_or("Call-ID", ""));
}

TEST_F(SubscriptionTest, ARefusalDoesNotEndTheRegistration) {
  subscribe();
  reply(request_, "403 Forbidden");
  EXPECT_TRUE(event("subscription_failed"));
  EXPECT_EQ(network_.sas.size(), 1U);
  notify(document("active", "active", "registered"), 1);
  expect("481");
}

}  // namespace
}  // namespace gstack::ims_client
