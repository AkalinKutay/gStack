#pragma once

#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "tests/ims/client/client.h"
#include "tests/ims/client/config.h"
#include "tests/ims/client/media.h"
#include "tests/ims/client/sip_message.h"
#include "tests/ims/client/timers.h"
#include "tests/ims/client/transport.h"

namespace gstack::ims_client {

// What the network challenges the SIM of TS 35.208, set 1, with: AMF 0000 and growing SQN. The
// values come from a separate Python implementation (cryptography, AES-ECB) that reproduces the
// published set.
struct TestChallenge {
  std::string_view sqn, nonce, res, ck, ik;
};
inline constexpr std::array<TestChallenge, 3> kChallenges{
    {{"000000000020", "ABEiM0RVZneImaq7zN3u/zy8MaQwBwAAOoUOheAU4SA=", "9d17cd1d46269624",
      "4461e8daf40de2d786931d9d4ae45f9f", "91ab134c94f05233daf7d74b9a3419e2"},
     {"000000000041", "ASNFZ4mrze8BI0VniavN75swfa9dCgAARRaul/Gr8oM=", "7e5346a7b655cfae",
      "3b6295ca262d93e452bf566c486d5a87", "5cfc34b878b71b3ddbb067d0e8e8b97a"},
     {"000000000062", "/ty6mHZUMhD+3LqYdlQyEMcvxYSZRwAAVnbG7cw9K9w=", "030d5e812b18afec",
      "f89312cfce2c9abb32f251dae4d1e289", "8cd865d22a9cbaaba911e16feb1b5daf"}}};

// Sockets, kernel and clock for tests: records what the client does, nothing leaves the process.
class FakeNetwork final : public SipTransport, public SaDatabase {
 public:
  struct Sent {
    Flow flow;
    SipMessage message;
  };
  struct Installed {
    SaSet sa;
    std::string ck;
    std::string ik;
  };

  Result<void> open(uint16_t port) override;
  void close(uint16_t port) override;
  void disconnect(uint16_t local_port, uint16_t remote_port) override;
  Result<void> send(const Flow& flow, std::string_view message) override;

  Result<void> guard(uint16_t port) override;
  void unguard(uint16_t port) override;
  Result<void> install(const SaSet& sa, const Block& ck, const Block& ik) override;
  void remove(const SaSet& sa) override;

  void advance(std::chrono::milliseconds time) { timers.advance_to(timers.now() + time); }

  TimerQueue timers{TimerQueue::Clock::time_point{}};
  std::deque<Sent> sent;
  std::vector<Installed> sas;
  std::set<uint16_t> open_ports;
  std::set<uint16_t> guarded_ports;
  bool broken = false;  // nothing can be sent
};

class FakeMedia final : public Media {
 public:
  explicit FakeMedia(uint16_t port) : port_(port) {}
  uint16_t port() const override { return port_; }
  void start(const MediaPath& path) override { paths().push_back(path); }
  MediaReport report() const override { return {.sent = 5, .received = 4}; }
  static std::vector<MediaPath>& paths();  // of all sessions, in order

 private:
  uint16_t port_;
};

// A client whose P-CSCF is the test. The answers are handwritten: the headers in the form that
// Kamailio gave in the measurements for ims.md 6.7, ports and paths as the standard wants them.
// The differences between the two are the subject of deviations_test.cpp.
class ClientTest : public testing::Test {
 protected:
  using Sent = FakeNetwork::Sent;

  ClientTest();
  void SetUp() override { start(); }
  void start();  // makes a client from config_

  // The next message, which must be this request or, with a number, this status.
  Sent expect(std::string_view what);
  void expect_silence();

  void execute(std::string_view command);  // must work
  void deliver(const std::string& text, const Flow& flow);
  // Answers over the path of the request, back from port_pc to port_us. header lines end with
  // "\r\n".
  void reply(const Sent& request, std::string_view status, const std::string& headers = "",
             const std::string& body = "");
  // The same with the flow chosen by the test.
  void reply_over(const Flow& flow, const Sent& request, std::string_view status,
                  const std::string& headers = "", const std::string& body = "");
  // Where a request from the P-CSCF arrives over the newest SAs, or over a certain set.
  Flow protected_flow() const;
  static Flow protected_flow(const SaSet& sa);

  // Headers of the network's answers to REGISTER.
  static std::string challenge(const TestChallenge& c, unsigned sa_number = 0,
                               uint16_t server_port = 6100);
  std::string accepted(const Sent& request, uint32_t expires = 3240) const;
  void register_ue();  // initial registration, without the subscription that follows it

  // Events since the last call; the JSON text of the first one with that name.
  std::optional<std::string> event(std::string_view name);
  std::string line_of(std::string_view name) { return event(name).value_or("no such event"); }

  ClientConfig config_;
  FakeNetwork network_;
  std::unique_ptr<Client> client_;
  std::vector<std::pair<std::string, std::string>> events_;
};

// The parameters of the Authorization header.
std::vector<Param> authorization(const SipMessage& message);
std::string parameter(const std::vector<Param>& params, std::string_view name);

}  // namespace gstack::ims_client
