#include "tests/ims/fake_diameter/server.h"

#include <gtest/gtest.h>

#include <string>
#include <thread>

#include "tests/ims/fake_diameter/cscf.h"
#include "tests/ims/fake_diameter/node_fixture.h"

namespace gstack::fake_diameter {
namespace {

using std::chrono::milliseconds;
using std::chrono::seconds;

// The server in its own thread, spoken to over TCP.
class ServerTest : public testing::Test {
 protected:
  void start(milliseconds idle_timeout = seconds(15)) {
    Server::Config config;
    config.node.realm = "ims.test";
    config.node.origin_host = "core.ims.test";
    config.node.idle_timeout = idle_timeout;
    config.port = 0;
    auto server = Server::open(std::move(config), two_subscribers(), log_);
    ASSERT_TRUE(server) << server.error().message;
    server_ = std::move(server).value();
    thread_ = std::thread([this] { EXPECT_TRUE(server_->run()); });
  }
  void TearDown() override {
    if (server_ != nullptr) server_->stop();
    if (thread_.joinable()) thread_.join();
  }

  Message exchange(CscfConnection& connection, const Message& request) {
    EXPECT_TRUE(connection.send(request));
    Result<Message> answer = connection.receive(seconds(10));
    EXPECT_TRUE(answer) << answer.error().message;
    if (!answer) return {};
    EXPECT_EQ(answer.value().hop_by_hop, request.hop_by_hop);
    return std::move(answer).value();
  }
  void open(CscfConnection& connection, CscfRequests& requests) {
    ASSERT_TRUE(connection.connect("127.0.0.1", server_->port()));
    ASSERT_EQ(result_code(exchange(connection, requests.capabilities_exchange())), 2001U);
  }

  EventLog log_{[](std::string_view) {}};
  std::unique_ptr<Server> server_;
  std::thread thread_;
};

TEST_F(ServerTest, ServesThreePeersAtOnce) {
  start();
  CscfRequests pcscf("pcscf.ims.test", "ims.test", kRxApplication);
  CscfRequests icscf("icscf.ims.test", "ims.test", kCxApplication);
  CscfRequests scscf("scscf.ims.test", "ims.test", kCxApplication);
  CscfConnection rx;
  CscfConnection icx;
  CscfConnection scx;
  open(rx, pcscf);
  open(icx, icscf);
  open(scx, scscf);

  EXPECT_EQ(experimental_result(exchange(icx, icscf.user_authorization(kImpi, kTemporaryImpu))),
            2001U);
  EXPECT_EQ(result_code(exchange(scx, scscf.multimedia_auth(kImpi, kTemporaryImpu, kScscfName))),
            2001U);
  EXPECT_EQ(experimental_result(exchange(icx, icscf.user_authorization(kImpi, kTemporaryImpu))),
            2002U);
  EXPECT_EQ(
      result_code(exchange(scx, scscf.server_assignment(kImpi, kTemporaryImpu, kScscfName, 1))),
      2001U);
  EXPECT_EQ(exchange(icx, icscf.location_info(kTelImpu)).avps.text(avp::kServerName), kScscfName);
  EXPECT_EQ(result_code(exchange(rx, pcscf.aa("s1", kSipImpu, "10.46.0.10", {}))), 2001U);
  EXPECT_EQ(result_code(exchange(rx, pcscf.session_termination("s1", 1))), 2001U);
}

TEST_F(ServerTest, HandlesMessagesInPiecesAndInBunches) {
  start();
  CscfRequests icscf("icscf.ims.test", "ims.test", kCxApplication);
  CscfConnection connection;
  open(connection, icscf);
  Bytes stream;
  for (int i = 0; i < 50; ++i) {
    const Bytes request = encode(icscf.location_info(kTelImpu));
    stream.insert(stream.end(), request.begin(), request.end());
  }
  const ByteView bytes(stream);
  ASSERT_TRUE(connection.send(bytes.first(3)));
  ASSERT_TRUE(connection.send(bytes.subspan(3, 1000)));
  ASSERT_TRUE(connection.send(bytes.subspan(1003)));
  for (int i = 0; i < 50; ++i) {
    const Result<Message> answer = connection.receive(seconds(10));
    ASSERT_TRUE(answer) << i;
    EXPECT_EQ(experimental_result(answer.value()), 5003U);
  }
}

TEST_F(ServerTest, ClosesAfterDisconnectPeer) {
  start();
  CscfRequests icscf("icscf.ims.test", "ims.test", kCxApplication);
  CscfConnection connection;
  open(connection, icscf);
  EXPECT_EQ(result_code(exchange(connection, icscf.disconnect_peer())), 2001U);
  const Result<Message> after = connection.receive(seconds(10));
  ASSERT_FALSE(after);
  EXPECT_EQ(after.error().code, Errc::io_error);
}

TEST_F(ServerTest, ClosesABrokenStreamButKeepsRunning) {
  start();
  CscfRequests icscf("icscf.ims.test", "ims.test", kCxApplication);
  CscfConnection connection;
  open(connection, icscf);
  ASSERT_TRUE(connection.send(ByteView(wire("01 000009 80 000118"))));
  const Result<Message> after = connection.receive(seconds(10));
  ASSERT_FALSE(after);
  EXPECT_NE(after.error().code, Errc::timeout);

  CscfRequests again("icscf.ims.test", "ims.test", kCxApplication);
  open(connection, again);
}

TEST_F(ServerTest, ClosesASilentPeer) {
  start(milliseconds(200));
  CscfRequests icscf("icscf.ims.test", "ims.test", kCxApplication);
  CscfConnection connection;
  open(connection, icscf);
  const Result<Message> after = connection.receive(seconds(10));
  ASSERT_FALSE(after);
  EXPECT_EQ(after.error().code, Errc::io_error);
}

TEST_F(ServerTest, ReportsAPortInUse) {
  start();
  Server::Config config;
  config.node.realm = "ims.test";
  config.port = server_->port();
  const auto second = Server::open(std::move(config), {}, log_);
  ASSERT_FALSE(second);
  EXPECT_EQ(second.error().code, Errc::io_error);
}

TEST(CscfConnection, ReportsTimeoutAndRefusal) {
  Result<Fd> listener = listen_tcp("127.0.0.1", 0);
  ASSERT_TRUE(listener);
  const uint16_t port = local_port(listener.value()).value();
  CscfConnection connection;
  ASSERT_TRUE(connection.connect("127.0.0.1", port));
  const Result<Message> message = connection.receive(milliseconds(1));
  ASSERT_FALSE(message);
  EXPECT_EQ(message.error().code, Errc::timeout);
  listener.value() = Fd();
  EXPECT_FALSE(connection.connect("127.0.0.1", port));
}

}  // namespace
}  // namespace gstack::fake_diameter
