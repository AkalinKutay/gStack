#include "tests/ims/client/test/fake_network.h"

#include <fmt/format.h>

#include <algorithm>
#include <utility>

#include "tests/ims/client/text.h"

namespace gstack::ims_client {

Result<void> FakeNetwork::open(uint16_t port) {
  EXPECT_TRUE(open_ports.insert(port).second) << port;
  return {};
}

void FakeNetwork::close(uint16_t port) { open_ports.erase(port); }

void FakeNetwork::disconnect(uint16_t, uint16_t) {}

Result<void> FakeNetwork::send(const Flow& flow, std::string_view message) {
  if (broken) return Error{Errc::io_error, "broken"};
  const Result<SipMessage> parsed = SipMessage::parse(message);
  EXPECT_TRUE(parsed) << message;
  EXPECT_TRUE(open_ports.contains(flow.local_port)) << flow.local_port;
  if (parsed) sent.push_back({flow, parsed.value()});
  return {};
}

Result<void> FakeNetwork::guard(uint16_t port) {
  EXPECT_FALSE(open_ports.contains(port)) << "the port was open without its guard";
  guarded_ports.insert(port);
  return {};
}

void FakeNetwork::unguard(uint16_t port) { guarded_ports.erase(port); }

Result<void> FakeNetwork::install(const SaSet& sa, const Block& ck, const Block& ik) {
  sas.push_back({sa, to_hex(ck), to_hex(ik)});
  return {};
}

void FakeNetwork::remove(const SaSet& sa) {
  const auto it = std::ranges::find_if(
      sas, [&](const Installed& entry) { return entry.sa.ue.spi_c == sa.ue.spi_c; });
  ASSERT_NE(it, sas.end());
  sas.erase(it);
}

std::vector<MediaPath>& FakeMedia::paths() {
  static std::vector<MediaPath> paths;
  return paths;
}

ClientTest::ClientTest() {
  config_.address = "10.46.0.10";
  config_.pcscf = "10.46.0.1";
  config_.domain = "ims.test";
  config_.impi = "001010000000001@ims.test";
  config_.impu = "sip:001010000000001@ims.test";
  EXPECT_TRUE(from_hex("465b5ce8b199b49faa5f0a2ee238a6bc", config_.k));  // TS 35.208, 4.3.1
  EXPECT_TRUE(from_hex("cd63cb71954a9f4e48a5994e37a02baf", config_.opc));
  config_.offers = {{"hmac-sha-1-96", "null"}};
  config_.transport = TransportChoice::udp;
  config_.codecs = {find_codec("EVS", 24400), find_codec("AMR-WB", 23850)};
  FakeMedia::paths().clear();
}

void ClientTest::start() {
  client_.reset();
  network_.sent.clear();
  network_.open_ports.clear();
  client_ = std::make_unique<Client>(
      config_, network_.timers, network_, network_,
      [port = uint16_t{49152}]() mutable -> Result<std::unique_ptr<Media>> {
        return std::unique_ptr<Media>(
            new FakeMedia(std::exchange(port, static_cast<uint16_t>(port + 2))));
      },
      [this](std::string_view name, const std::string& line) { events_.emplace_back(name, line); });
  ASSERT_TRUE(client_->start());
}

FakeNetwork::Sent ClientTest::expect(std::string_view what) {
  if (network_.sent.empty()) {
    ADD_FAILURE() << "nothing sent instead of " << what;
    return {{}, SipMessage::request("NONE", "none")};
  }
  Sent first = std::move(network_.sent.front());
  network_.sent.pop_front();
  const SipMessage& m = first.message;
  EXPECT_EQ(m.is_request() ? m.method() : fmt::format("{}", m.status()), what) << m.to_string();
  return first;
}

void ClientTest::expect_silence() {
  EXPECT_TRUE(network_.sent.empty()) << network_.sent.front().message.to_string();
}

void ClientTest::execute(std::string_view command) {
  const Result<void> done = client_->execute(command);
  EXPECT_TRUE(done) << command << ": " << done.error().message;
}

void ClientTest::deliver(const std::string& text, const Flow& flow) {
  const Result<SipMessage> message = SipMessage::parse(text);
  ASSERT_TRUE(message) << message.error().message << "\n" << text;
  client_->on_message(message.value(), flow);
}

Flow ClientTest::protected_flow() const { return protected_flow(network_.sas.back().sa); }

Flow ClientTest::protected_flow(const SaSet& sa) {
  return {.local_port = sa.ue.port_s, .remote_port = sa.pcscf.port_c};
}

void ClientTest::reply(const Sent& request, std::string_view status, const std::string& headers,
                       const std::string& body) {
  Flow flow = request.flow;
  for (const FakeNetwork::Installed& entry : network_.sas) {
    if (flow.local_port == entry.sa.ue.port_c && flow.protocol == Protocol::udp) {
      flow = {.local_port = entry.sa.ue.port_s, .remote_port = entry.sa.pcscf.port_c};
      break;
    }
  }
  reply_over(flow, request, status, headers, body);
}

void ClientTest::reply_over(const Flow& flow, const Sent& request, std::string_view status,
                            const std::string& headers, const std::string& body) {
  std::string text = fmt::format("SIP/2.0 {}\r\n", status);
  for (const std::string_view name : {"Via", "From", "To", "Call-ID", "CSeq"}) {
    std::string value = request.message.header_or(name, "");
    // The other end adds its tag; the test can give one of its own.
    const bool untagged = name == "To" && tag_of(value).empty() && !status.starts_with("100");
    if (untagged && headers.find("To: ") == std::string::npos) value += ";tag=net";
    if (name == "To" && headers.find("To: ") != std::string::npos) continue;
    text += fmt::format("{}: {}\r\n", name, value);
  }
  deliver(text + headers + fmt::format("Content-Length: {}\r\n\r\n", body.size()) + body, flow);
}

// SPIs and port_pc grow with every set, as Kamailio gives them out (ims.md 2.4, 2.5). port_ps
// stays (TS 33.203, 7.4.0) unless the test says otherwise.
std::string ClientTest::challenge(const TestChallenge& c, unsigned sa_number,
                                  uint16_t server_port) {
  return fmt::format(
      "WWW-Authenticate: Digest realm=\"ims.test\", nonce=\"{}\", algorithm=AKAv1-MD5, "
      "qop=\"auth\"\r\n"
      "Security-Server: ipsec-3gpp;q=0.1;prot=esp;mod=trans;spi-c={};spi-s={};port-c={};port-s={};"
      "alg=hmac-sha-1-96;ealg=null\r\n",
      c.nonce, 1073741824 + 2 * sa_number, 1073741825 + 2 * sa_number, 5100 + sa_number,
      server_port);
}

std::string ClientTest::accepted(const Sent& request, uint32_t expires) const {
  const Result<NameAddr> contact = parse_name_addr(request.message.header_or("Contact", ""));
  return fmt::format(
      "Contact: <{}>;expires={}\r\n"
      "Path: <sip:term@127.0.0.1:5061;lr>\r\n"
      "Service-Route: <sip:orig@127.0.0.1:5062;lr>\r\n"
      "P-Associated-URI: <sip:+447700900123@ims.test>, <tel:+447700900123>\r\n",
      contact ? contact.value().uri : "", expires);
}

void ClientTest::register_ue() {
  execute("register");
  reply(expect("REGISTER"), "401 Unauthorized", challenge(kChallenges[0]));
  const Sent answer = expect("REGISTER");
  reply(answer, "200 OK", accepted(answer));
  ASSERT_TRUE(event("registered"));
  if (config_.subscribe) expect("SUBSCRIBE");
}

std::optional<std::string> ClientTest::event(std::string_view name) {
  const auto it = std::ranges::find(events_, name, &std::pair<std::string, std::string>::first);
  std::optional<std::string> line;
  if (it != events_.end()) line = it->second;
  events_.clear();
  return line;
}

std::vector<Param> authorization(const SipMessage& message) {
  const std::string value = message.header_or("Authorization", "");
  return parse_params(std::string_view(value).substr(std::min(value.find(' '), value.size())), ',');
}

std::string parameter(const std::vector<Param>& params, std::string_view name) {
  const std::string* value = find_param(params, name);
  return value != nullptr ? *value : "<none>";
}

}  // namespace gstack::ims_client
