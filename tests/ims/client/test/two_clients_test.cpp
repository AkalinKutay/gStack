// Two clients that hear each other over a line that may lose messages. The standard's side of each
// message is checked elsewhere; here the question is whether both ends always finish.

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <deque>
#include <memory>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "tests/ims/client/test/fake_network.h"

namespace gstack::ims_client {
namespace {

using std::chrono::milliseconds;
using std::chrono::seconds;

struct Phone {
  explicit Phone(const std::string& address) {
    config.address = address;
    config.pcscf = "10.46.0.1";
    config.domain = "ims.test";
    config.impi = address + "@ims.test";
    config.impu = "sip:" + address + "@ims.test";
    config.security = SecurityMode::none;
    config.subscribe = false;
    config.transport = TransportChoice::udp;
    config.codecs = {find_codec("AMR-WB", 23850)};
    config.tolerate = {Deviation::route};  // the line is no proxy, so requests name the other phone
    client = std::make_unique<Client>(
        config, network.timers, network, network,
        []() -> Result<std::unique_ptr<Media>> {
          return std::unique_ptr<Media>(new FakeMedia(49152));
        },
        [this](std::string_view name, const std::string&) {
          if (name != "deviation") events.emplace_back(name);
        });
    EXPECT_TRUE(client->start());
    EXPECT_TRUE(client->execute("register"));
    const SipMessage request = network.sent.front().message;
    network.sent.clear();
    SipMessage accepted = SipMessage::response_to(request, 200, "OK");
    accepted.add("Contact", request.header_or("Contact", ""));
    client->on_message(accepted, {.local_port = 5060, .remote_port = 5060});
    events.clear();
  }

  bool has(std::string_view name) const { return std::ranges::find(events, name) != events.end(); }

  ClientConfig config;
  FakeNetwork network;
  std::unique_ptr<Client> client;
  std::vector<std::string> events;
};

class Line {
 public:
  Line(unsigned loss_percent, uint32_t seed) : loss_percent_(loss_percent), random_(seed) {}

  // Carries messages both ways for this long. A message takes one step; without one on its way the
  // time goes straight to the next timer.
  void run(milliseconds time) {
    const auto end = a.network.timers.now() + time;
    while (a.network.timers.now() < end) {
      const std::deque<FakeNetwork::Sent> to_b = std::exchange(a.network.sent, {});
      const std::deque<FakeNetwork::Sent> to_a = std::exchange(b.network.sent, {});
      carry(to_b, b);
      carry(to_a, a);
      auto next = a.network.timers.now() + kStep;
      if (a.network.sent.empty() && b.network.sent.empty()) {
        const auto due =
            std::min(a.network.timers.next().value_or(end), b.network.timers.next().value_or(end));
        next = std::clamp(due, next, std::max(next, end));
      }
      a.network.timers.advance_to(next);
      b.network.timers.advance_to(next);
    }
  }

  Phone a{"10.46.0.10"};
  Phone b{"10.46.0.11"};

  static constexpr milliseconds kStep{20};

 private:
  void carry(const std::deque<FakeNetwork::Sent>& messages, Phone& to) {
    for (const FakeNetwork::Sent& sent : messages) {
      if (random_() % 100 < loss_percent_) continue;
      const Result<SipMessage> message = SipMessage::parse(sent.message.to_string());
      ASSERT_TRUE(message);
      to.client->on_message(message.value(), {.local_port = 5060, .remote_port = 5060});
    }
  }

  unsigned loss_percent_;
  std::mt19937 random_;
};

using Events = std::vector<std::string>;

TEST(TwoClients, TalkWithPreconditions) {
  Line line(0, 1);
  EXPECT_TRUE(line.a.client->execute("call sip:b@ims.test"));
  line.run(milliseconds(2000));
  EXPECT_EQ(line.a.events,
            (Events{"calling", "progress", "resources", "progress", "ringing", "established"}));
  EXPECT_EQ(line.b.events, (Events{"incoming", "resources", "ringing", "established"}));
  EXPECT_TRUE(line.b.client->execute("hold"));
  line.run(milliseconds(100));
  EXPECT_EQ(line.a.events.back(), "modified");
  EXPECT_EQ(line.b.events.back(), "modified");
  EXPECT_TRUE(line.b.client->execute("hangup"));
  line.run(milliseconds(100));
  EXPECT_EQ(line.a.events.back(), "ended");
  EXPECT_EQ(line.b.events.back(), "ended");
}

// One message in four is lost. Every call goes through or ends, and both ends agree on it. In 300 s
// a transaction and the BYE after it can both run into their timeouts of 128 s.
TEST(TwoClients, AgreeOnEveryCallOverALossyLine) {
  constexpr seconds kAllTimers{300};
  int established = 0;
  for (uint32_t seed = 0; seed < 300; ++seed) {
    Line line(25, seed);
    EXPECT_TRUE(line.a.client->execute("call sip:b@ims.test"));
    line.run(kAllTimers);
    if (line.a.has("established") && !line.a.has("ended")) {
      ++established;
      EXPECT_FALSE(line.b.has("ended")) << seed;
      EXPECT_TRUE(line.a.client->execute("hold")) << seed;
      line.run(kAllTimers);
      EXPECT_TRUE(line.a.has("modified") || line.a.has("modify_failed")) << seed;
      if (!line.a.has("ended")) {
        EXPECT_TRUE(line.a.client->execute("hangup")) << seed;
      }
      line.run(kAllTimers);
    }
    EXPECT_TRUE(line.a.has("ended")) << seed;
    EXPECT_EQ(line.b.has("incoming"), line.b.has("ended")) << seed;
    EXPECT_LE(std::ranges::count(line.a.events, "established"), 1) << seed;
  }
  EXPECT_GE(established, 290);  // 64 * T1 leave about ten attempts for each message
}

}  // namespace
}  // namespace gstack::ims_client
