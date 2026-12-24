#include "tests/ims/client/transactions.h"

#include <gtest/gtest.h>

#include <chrono>
#include <optional>
#include <string>
#include <vector>

#include "tests/ims/client/test/fake_network.h"
#include "tests/ims/client/text.h"

namespace gstack::ims_client {
namespace {

using std::chrono::milliseconds;
using std::chrono::seconds;

constexpr Flow kUdp{.protocol = Protocol::udp, .local_port = 5070, .remote_port = 6100};
constexpr Flow kTcp{.protocol = Protocol::tcp, .local_port = 5070, .remote_port = 6100};

class TransactionsTest : public testing::Test {
 protected:
  TransactionsTest() { EXPECT_TRUE(network_.open(5070)); }

  static SipMessage request(std::string_view method) {
    SipMessage message = SipMessage::request(method, "sip:b@h");
    message.add("Max-Forwards", "70");
    message.add("Route", "<sip:10.46.0.1:6100;lr>");
    message.add("From", "<sip:a@h>;tag=1");
    message.add("To", "<sip:b@h>");
    message.add("Call-ID", "c");
    message.add("CSeq", "7 " + std::string(method));
    return message;
  }

  std::string send(std::string_view method, const Flow& flow = kUdp) {
    return transactions_.send(request(method), flow, 5071, [this](const SipMessage* response) {
      results_.push_back(response != nullptr ? response->status() : 0);
    });
  }

  void answer(const SipMessage& to, int status) {
    transactions_.on_message(SipMessage::response_to(to, status, "x"), kUdp);
  }

  SipMessage sent(size_t index) const { return network_.sent.at(index).message; }

  // Seconds at which something was sent until the given time.
  std::vector<int64_t> sending_times(seconds until) {
    std::vector<int64_t> times;
    for (seconds now{0}; now <= until; now += seconds(1)) {
      network_.timers.advance_to(TimerQueue::Clock::time_point(now));
      if (network_.sent.size() > count_) times.push_back(now.count());
      count_ = network_.sent.size();
    }
    return times;
  }

  SipMessage incoming(const std::string& start, const std::string& via, const std::string& cseq) {
    return SipMessage::parse(start + " SIP/2.0\r\nVia: " + via + "\r\nFrom: <sip:x>;tag=9\r\n" +
                             "To: <sip:a@h>\r\nCall-ID: k\r\nCSeq: " + cseq + "\r\n\r\n")
        .value();
  }

  FakeNetwork network_;
  std::vector<int> results_;
  std::vector<std::string> requests_;
  size_t count_ = 0;
  bool reachable_ = true;
  Transactions transactions_{
      network_.timers,
      network_,
      "10.46.0.10",
      "10.46.0.1",
      SipTimers{},
      [this](const SipMessage& message, const Flow&) { requests_.push_back(message.method()); },
      [this](const Flow& received, const Via& via) {
        return reachable_ ? std::optional(Flow{.protocol = received.protocol,
                                               .local_port = received.local_port,
                                               .remote_port = via.port})
                          : std::nullopt;
      }};
};

// RFC 3261, 17.1.2.2 with T1 2 s and T2 16 s of TS 24.229, Table 7.7.1: E doubles up to T2, F is
// 64 * T1 = 128 s.
TEST_F(TransactionsTest, RepeatsARequestUntilTimerF) {
  send("OPTIONS");
  EXPECT_EQ(sending_times(seconds(127)),
            (std::vector<int64_t>{0, 2, 6, 14, 30, 46, 62, 78, 94, 110, 126}));
  EXPECT_TRUE(results_.empty());
  network_.advance(seconds(1));
  EXPECT_EQ(results_, std::vector<int>{0});
}

// 17.1.1.2: A doubles without a limit.
TEST_F(TransactionsTest, RepeatsAnInviteUntilTheFirstResponse) {
  send("INVITE");
  EXPECT_EQ(sending_times(seconds(40)), (std::vector<int64_t>{0, 2, 6, 14, 30}));
  answer(sent(0), 180);
  network_.advance(seconds(1000));
  EXPECT_EQ(network_.sent.size(), 5U);
  EXPECT_EQ(results_, std::vector<int>{180});
}

TEST_F(TransactionsTest, DoesNotRepeatOverTcp) {
  send("OPTIONS", kTcp);
  EXPECT_EQ(sent(0).header_or("Via", "").rfind("SIP/2.0/TCP 10.46.0.10:5071;branch=z9hG4bK", 0),
            0U);
  EXPECT_EQ(sending_times(seconds(127)), std::vector<int64_t>{0});
  network_.advance(seconds(2));
  EXPECT_EQ(results_, std::vector<int>{0});
}

TEST_F(TransactionsTest, ReportsAMessageThatCannotBeSentLater) {
  network_.broken = true;
  send("OPTIONS");
  EXPECT_TRUE(results_.empty());
  network_.advance(milliseconds(0));
  EXPECT_EQ(results_, std::vector<int>{0});
}

TEST_F(TransactionsTest, ABrokenConnectionEndsWhatWaitsOnIt) {
  send("OPTIONS", kTcp);
  send("INVITE", kTcp);
  answer(sent(1), 180);  // its final response may come on a new connection
  transactions_.on_broken(kUdp);
  network_.advance(milliseconds(0));
  EXPECT_EQ(results_, std::vector<int>{180});
  transactions_.on_broken(kTcp);
  network_.advance(milliseconds(0));
  EXPECT_EQ(results_, (std::vector<int>{180, 0}));
}

// 17.1.1.3: same Request-URI, branch, route and number; To of the response.
TEST_F(TransactionsTest, AcknowledgesARejectedInvite) {
  send("INVITE");
  SipMessage rejection = SipMessage::response_to(sent(0), 486, "Busy Here");
  rejection.set("To", "<sip:b@h>;tag=z");
  transactions_.on_message(rejection, kUdp);
  ASSERT_EQ(network_.sent.size(), 2U);
  EXPECT_EQ(sent(1).first_line(), "ACK sip:b@h SIP/2.0");
  EXPECT_EQ(sent(1).header_or("Via", ""), sent(0).header_or("Via", "x"));
  EXPECT_EQ(sent(1).header_or("Route", ""), "<sip:10.46.0.1:6100;lr>");
  EXPECT_EQ(sent(1).header_or("To", ""), "<sip:b@h>;tag=z");
  EXPECT_EQ(sent(1).header_or("CSeq", ""), "7 ACK");
  transactions_.on_message(rejection, kUdp);
  EXPECT_EQ(network_.sent.size(), 3U);  // ACK again, but one report
  EXPECT_EQ(results_, std::vector<int>{486});
}

// RFC 6026: every 2xx goes to the user, who acknowledges it.
TEST_F(TransactionsTest, PassesEveryAcceptance) {
  send("INVITE");
  answer(sent(0), 200);
  answer(sent(0), 200);
  EXPECT_EQ(results_, (std::vector<int>{200, 200}));
  EXPECT_EQ(network_.sent.size(), 1U);
}

// 9.1: Via and number of the INVITE.
TEST_F(TransactionsTest, CancelsTheInvite) {
  const std::string branch = send("INVITE");
  answer(sent(0), 100);
  transactions_.cancel(branch, "RELEASE_CAUSE;cause=1");
  ASSERT_EQ(network_.sent.size(), 2U);
  const SipMessage cancel = sent(1);
  EXPECT_EQ(cancel.first_line(), "CANCEL sip:b@h SIP/2.0");
  EXPECT_EQ(cancel.headers("Via"), sent(0).headers("Via"));
  EXPECT_EQ(cancel.header_or("CSeq", ""), "7 CANCEL");
  EXPECT_EQ(cancel.header_or("To", ""), "<sip:b@h>");
  EXPECT_EQ(cancel.header_or("Reason", ""), "RELEASE_CAUSE;cause=1");
  answer(cancel, 200);
  answer(sent(0), 487);
  EXPECT_EQ(results_, (std::vector<int>{100, 487}));
}

// 9.1: "If there is no final response for the original request in 64*T1 seconds, the client SHOULD
// then consider the original transaction cancelled", also if the callee rings on.
TEST_F(TransactionsTest, ACancelledInviteDoesNotWaitForever) {
  const std::string branch = send("INVITE");
  answer(sent(0), 180);
  network_.advance(seconds(1000));  // ringing has no limit
  transactions_.cancel(branch, "x");
  answer(sent(1), 200);
  network_.advance(seconds(100));
  answer(sent(0), 180);
  network_.advance(seconds(27));
  EXPECT_EQ(results_, (std::vector<int>{180, 180}));
  network_.advance(seconds(1));
  EXPECT_EQ(results_, (std::vector<int>{180, 180, 0}));
  network_.sent.clear();
  transactions_.cancel(branch, "x");
  EXPECT_TRUE(network_.sent.empty());
}

TEST_F(TransactionsTest, ACancelAfterTheAnswerHasNoEffect) {
  const std::string branch = send("INVITE");
  answer(sent(0), 200);
  transactions_.cancel(branch, "x");
  EXPECT_EQ(network_.sent.size(), 1U);
}

TEST_F(TransactionsTest, ReportsARequestWithoutAWayLater) {
  transactions_.refuse([this](const SipMessage* response) {
    results_.push_back(response != nullptr ? response->status() : 0);
  });
  EXPECT_TRUE(results_.empty());
  network_.advance(milliseconds(0));
  EXPECT_EQ(results_, std::vector<int>{0});
  EXPECT_TRUE(network_.sent.empty());
}

// 8.1.3.3 and 18.1.2.
TEST_F(TransactionsTest, FindsFaultWithAForeignVia) {
  send("OPTIONS");
  const std::string via = sent(0).header_or("Via", "");
  const std::string tail = via.substr(via.find(";branch"));
  const auto problem = [this](const std::string& vias) {
    const Result<SipMessage> response =
        SipMessage::parse("SIP/2.0 200 OK\r\n" + vias + "CSeq: 7 OPTIONS\r\n\r\n");
    const char* text = transactions_.problem(response.value());
    return std::string(text != nullptr ? text : "");
  };
  EXPECT_EQ(problem("Via: " + via + "\r\n"), "");
  EXPECT_EQ(problem("Via: " + via + ";received=10.46.0.10\r\n"), "");
  EXPECT_EQ(problem("Via: " + via + "\r\nVia: SIP/2.0/UDP x;branch=z9hG4bKx\r\n"),
            "response with more than one Via");
  EXPECT_EQ(problem("Via: " + via + ", SIP/2.0/UDP x;branch=z9hG4bKx\r\n"),
            "response with more than one Via");
  EXPECT_EQ(problem("Via: SIP/2.0/UDP 10.46.0.11:5071" + tail + "\r\n"),
            "response for another sender");
  EXPECT_EQ(problem("Via: SIP/2.0/UDP 10.46.0.10:5070" + tail + "\r\n"),
            "response for another sender");
  EXPECT_EQ(problem("Via: SIP/2.0/UDP 10.46.0.11:5071;branch=z9hG4bKold\r\n"), "");
  EXPECT_EQ(problem(""), "");
  EXPECT_STREQ(transactions_.problem(incoming("BYE sip:a@h", "SIP/2.0/UDP x", "1 BYE")),
               "request without a usable Via");
}

TEST_F(TransactionsTest, AnswersARepeatedRequestAgain) {
  const SipMessage bye =
      incoming("BYE sip:a@h", "SIP/2.0/UDP 10.46.0.1:5100;branch=z9hG4bKq", "1 BYE");
  transactions_.on_message(bye, kUdp);
  EXPECT_EQ(requests_, std::vector<std::string>{"BYE"});
  transactions_.on_message(bye, kUdp);  // no answer yet
  transactions_.respond(bye, SipMessage::response_to(bye, 200, "OK"));
  transactions_.on_message(bye, kUdp);
  EXPECT_EQ(requests_.size(), 1U);
  ASSERT_EQ(network_.sent.size(), 2U);
  EXPECT_EQ(network_.sent[0].flow.remote_port, 5100);  // the port of the Via (18.2.2)
}

TEST_F(TransactionsTest, KeepsAnAnswerWithoutAWayToItself) {
  reachable_ = false;
  const SipMessage invite =
      incoming("INVITE sip:a@h", "SIP/2.0/UDP 10.46.0.1:5100;branch=z9hG4bKi", "1 INVITE");
  transactions_.on_message(invite, kUdp);
  transactions_.respond(invite, SipMessage::response_to(invite, 180, "Ringing"));
  transactions_.repeat_response(invite);
  transactions_.on_message(invite, kUdp);
  EXPECT_FALSE(transactions_.uses(5070, 5100));
  transactions_.respond(invite, SipMessage::response_to(invite, 486, "Busy Here"));
  EXPECT_TRUE(sending_times(seconds(200)).empty());
  EXPECT_EQ(requests_.size(), 1U);
}

// RFC 6026, 7.1: "The server transaction MUST NOT generate 2xx retransmissions on its own."
TEST_F(TransactionsTest, AbsorbsARepeatedInviteAfterItsAcceptance) {
  const SipMessage invite =
      incoming("INVITE sip:a@h", "SIP/2.0/UDP 10.46.0.1:5100;branch=z9hG4bKi", "1 INVITE");
  transactions_.on_message(invite, kUdp);
  transactions_.respond(invite, SipMessage::response_to(invite, 180, "Ringing"));
  transactions_.on_message(invite, kUdp);
  EXPECT_EQ(network_.sent.size(), 2U);
  transactions_.respond(invite, SipMessage::response_to(invite, 200, "OK"));
  EXPECT_EQ(network_.sent.size(), 3U);
  transactions_.on_message(invite, kUdp);
  EXPECT_EQ(network_.sent.size(), 3U);
  transactions_.repeat_response(invite);
  EXPECT_EQ(network_.sent.size(), 4U);
  EXPECT_EQ(requests_.size(), 1U);
}

// 7.3.1: several values in one line are the same as several lines. The ACK of a rejection carries
// only the first one.
TEST_F(TransactionsTest, MatchesAnAckToAnInviteWithViasInOneLine) {
  const std::string first = "SIP/2.0/UDP 10.46.0.1:5100;branch=z9hG4bKi";
  const SipMessage invite = incoming(
      "INVITE sip:a@h", first + ", SIP/2.0/UDP 10.46.0.11:5070;branch=z9hG4bKj;rport", "1 INVITE");
  transactions_.on_message(invite, kUdp);
  transactions_.respond(invite, SipMessage::response_to(invite, 486, "Busy Here"));
  EXPECT_EQ(sent(0).headers("Via"),
            (std::vector<std::string>{first, "SIP/2.0/UDP 10.46.0.11:5070;branch=z9hG4bKj;rport"}));
  transactions_.on_message(incoming("ACK sip:a@h", first, "1 ACK"), kUdp);
  EXPECT_EQ(sending_times(seconds(200)), std::vector<int64_t>{0});
}

// 17.2.1, timer G: T1 doubling up to T2, until the ACK.
TEST_F(TransactionsTest, RepeatsARejectionUntilItsAck) {
  const std::string via = "SIP/2.0/UDP 10.46.0.1:5100;branch=z9hG4bKi";
  const SipMessage invite = incoming("INVITE sip:a@h", via, "1 INVITE");
  transactions_.on_message(invite, kUdp);
  transactions_.respond(invite, SipMessage::response_to(invite, 486, "Busy Here"));
  EXPECT_EQ(sending_times(seconds(50)), (std::vector<int64_t>{0, 2, 6, 14, 30, 46}));
  transactions_.on_message(incoming("ACK sip:a@h", via, "1 ACK"), kUdp);
  EXPECT_TRUE(sending_times(seconds(300)).empty());
  EXPECT_EQ(requests_, std::vector<std::string>{"INVITE"});  // the ACK stays here
}

TEST_F(TransactionsTest, PassesTheAckOfAnAcceptance) {
  const SipMessage invite =
      incoming("INVITE sip:a@h", "SIP/2.0/UDP 10.46.0.1:5100;branch=z9hG4bKi", "1 INVITE");
  transactions_.on_message(invite, kUdp);
  transactions_.respond(invite, SipMessage::response_to(invite, 200, "OK"));
  transactions_.on_message(
      incoming("ACK sip:a@h", "SIP/2.0/UDP 10.46.0.1:5100;branch=z9hG4bKj", "1 ACK"), kUdp);
  EXPECT_EQ(requests_, (std::vector<std::string>{"INVITE", "ACK"}));
}

TEST_F(TransactionsTest, EndsWhatUsesAbandonedPorts) {
  send("OPTIONS");
  send("INVITE");
  answer(sent(1), 180);
  transactions_.abandon(5070, 6101);
  network_.advance(milliseconds(0));
  EXPECT_EQ(results_, std::vector<int>{180});
  transactions_.abandon(5070, 6100);
  EXPECT_EQ(results_.size(), 1U);
  network_.advance(milliseconds(0));
  EXPECT_EQ(results_, (std::vector<int>{180, 0, 0}));
  EXPECT_TRUE(sending_times(seconds(200)).size() <= 1);
}

TEST_F(TransactionsTest, KnowsWhichPortsAreInUse) {
  EXPECT_FALSE(transactions_.uses(5070, 6100));
  send("OPTIONS");
  EXPECT_TRUE(transactions_.uses(5070, 6100));
  EXPECT_FALSE(transactions_.uses(5070, 6101));
  answer(sent(0), 200);
  EXPECT_FALSE(transactions_.uses(5070, 6100));
}

}  // namespace
}  // namespace gstack::ims_client
