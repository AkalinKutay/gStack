#pragma once

#include <gtest/gtest.h>

#include <chrono>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "tests/ims/fake_diameter/cscf.h"
#include "tests/ims/fake_diameter/node.h"
#include "tests/ims/fake_diameter/wire.h"

namespace gstack::fake_diameter {

inline constexpr std::string_view kImpi = "001010000000001@ims.test";
inline constexpr std::string_view kSipImpu = "sip:+447700900123@ims.test";
inline constexpr std::string_view kTelImpu = "tel:+447700900123";
inline constexpr std::string_view kTemporaryImpu = "sip:001010000000001@ims.test";
inline constexpr std::string_view kScscfName = "sip:scscf.ims.test:5062";

template <size_t N>
std::array<uint8_t, N> octets(std::string_view hex) {
  std::array<uint8_t, N> out{};
  const Bytes bytes = from_hex(hex).value();
  if (bytes.size() == N) std::ranges::copy(bytes, out.begin());
  return out;
}

// K, OPc and RAND of test set 1: TS 35.208 V17.0.0 4.3.1.
inline AkaKeys set_1_keys() {
  return {octets<16>("465b5ce8 b199b49f aa5f0a2e e238a6bc"),
          octets<16>("cd63cb71 954a9f4e 48a5994e 37a02baf")};
}
inline Block set_1_rand() { return octets<16>("23553cbe 9637a89d 218ae64d ae47bf35"); }

inline std::vector<Subscriber> two_subscribers() {
  Subscriber first;
  first.private_identity = kImpi;
  first.keys = set_1_keys();
  first.identities = {
      {std::string(kSipImpu)}, {std::string(kTelImpu)}, {std::string(kTemporaryImpu), true}};
  Subscriber second = first;
  second.private_identity = "001010000000002@ims.test";
  second.identities = {{"sip:+447700900124@ims.test"}, {"tel:+447700900124"}};
  return {first, second};
}

// The node with recorded connections. Links 1, 2 and 3 are the P-, I- and S-CSCF.
class NodeTest : public testing::Test, protected Transport {
 protected:
  static constexpr LinkId kPcscf = 1;
  static constexpr LinkId kIcscf = 2;
  static constexpr LinkId kScscf = 3;

  void send(LinkId link, const Bytes& message) override { sent_[link].push_back(message); }
  void close(LinkId link) override { closed_.push_back(link); }

  // The only message that the node sends in reply.
  Bytes reply(LinkId link, const Bytes& message) {
    sent_[link].clear();
    node_.on_message(link, message, now_);
    EXPECT_EQ(sent_[link].size(), 1U);
    return sent_[link].empty() ? Bytes{} : sent_[link].back();
  }
  Message reply(LinkId link, const Message& message) {
    Result<Message> decoded = decode(reply(link, encode(message)));
    EXPECT_TRUE(decoded);
    return decoded ? std::move(decoded).value() : Message{};
  }
  // What the node sent on its own.
  Bytes last_sent(LinkId link) { return sent_[link].empty() ? Bytes{} : sent_[link].back(); }

  void connect(LinkId link, CscfRequests& requests) {
    node_.on_connect(link, now_);
    const Message answer = reply(link, requests.capabilities_exchange());
    EXPECT_EQ(answer.avps.u32(avp::kResultCode), result::kSuccess);
  }
  void connect_all() {
    connect(kPcscf, pcscf_);
    connect(kIcscf, icscf_);
    connect(kScscf, scscf_);
  }
  void register_subscriber() {
    reply(kScscf, scscf_.multimedia_auth(kImpi, kTemporaryImpu, kScscfName));
    reply(kScscf, scscf_.server_assignment(kImpi, kTemporaryImpu, kScscfName, 1));
  }

  Node::Time now_{std::chrono::hours(1)};
  std::map<LinkId, std::vector<Bytes>> sent_;
  std::vector<LinkId> closed_;
  std::vector<std::string> events_;
  EventLog log_{[this](std::string_view line) { events_.emplace_back(line); }};
  Node node_{Node::Config{.realm = "ims.test", .origin_host = "core.ims.test"},
             Hss(two_subscribers(), set_1_rand), *this, log_};
  CscfRequests pcscf_{"pcscf.ims.test", "ims.test", kRxApplication, 7};
  CscfRequests icscf_{"icscf.ims.test", "ims.test", kCxApplication, 7};
  CscfRequests scscf_{"scscf.ims.test", "ims.test", kCxApplication, 7};
};

// Code of the Experimental-Result, which must name 3GPP and exclude a Result-Code.
inline uint32_t experimental_result(const Message& message) {
  EXPECT_EQ(message.avps.find(avp::kResultCode), nullptr);
  const std::optional<AvpList> members = message.avps.group(avp::kExperimentalResult);
  if (!members) return 0;
  EXPECT_EQ(members->u32(avp::kVendorId), kVendor3gpp);
  return members->u32(avp::kExperimentalResultCode).value_or(0);
}

inline uint32_t result_code(const Message& message) {
  EXPECT_EQ(message.avps.find(avp::kExperimentalResult), nullptr);
  return message.avps.u32(avp::kResultCode).value_or(0);
}

}  // namespace gstack::fake_diameter
