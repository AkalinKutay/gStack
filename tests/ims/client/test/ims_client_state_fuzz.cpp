// The client against a network that answers, asks, stays silent and changes its mind as the fuzzer
// likes. The fake sockets and the fake kernel end the program if the client breaks a rule of
// TS 33.203, 7.1, or keeps something; every call that began has to end.

#include <fmt/format.h>
#include <fuzzer/FuzzedDataProvider.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "tests/ims/client/aka.h"
#include "tests/ims/client/client.h"
#include "tests/ims/client/text.h"

namespace gstack::ims_client {
namespace {

using std::chrono::milliseconds;
using std::chrono::seconds;

void check(bool condition, const char* what) {
  if (condition) return;
  static_cast<void>(std::fprintf(stderr, "broken: %s\n", what));
  std::abort();
}

constexpr size_t kRemembered = 32;  // messages of the client that the network can refer to

class Network final : public SipTransport, public SaDatabase {
 public:
  struct Sent {
    Flow flow;
    SipMessage message;
  };

  Network(TimerQueue& timers, bool ipsec) : timers_(timers), ipsec_(ipsec) {}

  Result<void> open(uint16_t port) override {
    check(port == 5060 || guarded_.contains(port), "a protected port opens without its guard");
    check(ports_.insert(port).second, "a port is opened twice");
    return {};
  }
  void close(uint16_t port) override { ports_.erase(port); }
  void disconnect(uint16_t, uint16_t) override {}
  Result<void> send(const Flow& flow, std::string_view text) override {
    if (broken) return Error{Errc::io_error, "broken"};
    check(ports_.contains(flow.local_port), "sent from a closed port");
    const Result<SipMessage> parsed = SipMessage::parse(text);
    check(static_cast<bool>(parsed), "sent something that is no SIP message");
    const SipMessage& message = parsed.value();
    if (flow.local_port == 5060) {
      const std::string method = message.cseq().value_or(CSeq{}).method;
      check(!ipsec_ || method == "REGISTER", "unprotected although IPsec is in use");
    } else {
      check(std::ranges::any_of(sas, [&](const SaSet& sa) { return covers(sa, flow); }),
            "sent between ports without an SA");
    }
    sent.push_back({flow, message});
    if (sent.size() > kRemembered) sent.pop_front();
    return {};
  }

  Result<void> guard(uint16_t port) override {
    check(!ports_.contains(port), "the guard comes after the port");
    guarded_.insert(port);
    return {};
  }
  void unguard(uint16_t port) override { guarded_.erase(port); }
  Result<void> install(const SaSet& sa, const Block&, const Block&) override {
    if (broken) return Error{Errc::io_error, "broken"};
    sas.push_back(sa);
    check(sas.size() <= 3, "more than six SAs in one direction");
    return {};
  }
  void remove(const SaSet& sa) override {
    std::erase_if(sas, [&](const SaSet& s) { return s.ue.spi_c == sa.ue.spi_c; });
  }

  static bool covers(const SaSet& sa, const Flow& flow) {
    return (flow.local_port == sa.ue.port_c && flow.remote_port == sa.pcscf.port_s) ||
           (flow.local_port == sa.ue.port_s && flow.remote_port == sa.pcscf.port_c);
  }
  void check_empty() const {
    check(sas.empty(), "SAs left behind");
    check(guarded_.empty(), "guards left behind");
    check(!timers_.next(), "timers left behind");
  }

  std::deque<Sent> sent;
  std::vector<SaSet> sas;
  bool broken = false;

 private:
  TimerQueue& timers_;
  bool ipsec_;
  std::set<uint16_t> ports_;
  std::set<uint16_t> guarded_;
};

class NoMedia final : public Media {
 public:
  uint16_t port() const override { return 49152; }
  void start(const MediaPath&) override {}
  MediaReport report() const override { return {}; }
};

class Scenario {
 public:
  explicit Scenario(FuzzedDataProvider& input)
      : input_(input),
        config_(configuration(input)),
        network_(timers_, config_.security == SecurityMode::ipsec),
        client_(std::make_unique<Client>(
            config_, timers_, network_, network_,
            [this]() -> Result<std::unique_ptr<Media>> {
              if (network_.broken) return Error{Errc::no_resource, "no port"};
              return std::unique_ptr<Media>(new NoMedia);
            },
            [this](std::string_view name, const std::string& line) { on_event(name, line); })) {
    check(static_cast<bool>(client_->start()), "start");
    static_cast<void>(client_->execute("register"));
  }

  void run() {
    for (int steps = 0; input_.remaining_bytes() > 0 && steps < 200; ++steps) step();
    finish();
  }

 private:
  static ClientConfig configuration(FuzzedDataProvider& input) {
    ClientConfig config;
    config.address = "10.46.0.10";
    config.pcscf = "10.46.0.1";
    config.domain = "ims.test";
    config.impi = "i@ims.test";
    config.impu = "sip:i@ims.test";
    config.k.fill(1);
    config.opc.fill(2);
    config.offers = {{"hmac-sha-1-96", "null"}};
    config.codecs = {find_codec("AMR-WB", 23850)};
    config.security =
        input.ConsumeProbability<float>() < 0.8F ? SecurityMode::ipsec : SecurityMode::none;
    config.transport = input.PickValueInArray(
        {TransportChoice::udp, TransportChoice::automatic, TransportChoice::tcp});
    config.renew = input.ConsumeBool();
    config.subscribe = input.ConsumeBool();
    config.preconditions = input.ConsumeBool();
    config.reserve = input.ConsumeBool();
    config.answer = input.ConsumeBool();
    for (const auto& [name, deviation] : deviation_names()) {
      if (input.ConsumeBool()) config.tolerate.push_back(deviation);
    }
    return config;
  }

  void on_event(std::string_view name, const std::string& line) {
    constexpr std::string_view kCall = "\"call\":";
    const size_t at = line.find(kCall);
    if (at == std::string::npos) return;
    std::string_view rest = std::string_view(line).substr(at + kCall.size());
    const int call = parse_number<int>(rest.substr(0, rest.find_first_of(",}"))).value_or(0);
    if (name == "calling" || name == "incoming") {
      check(open_calls_.insert(call).second, "a call begins twice");
    } else if (name == "ended") {
      open_calls_.erase(call);  // a refused INVITE ends without having begun
    } else {
      check(open_calls_.contains(call), "an event of a call that is not there");
    }
  }

  void step() {
    switch (input_.ConsumeIntegralInRange(0, 9)) {
      case 0:
      case 1:
      case 2:
      case 3:
        return answer();
      case 4:
      case 5:
      case 6:
        return ask();
      case 7:
        return command();
      case 8:
        timers_.advance_to(timers_.now() + milliseconds(input_.PickValueInArray(
                                               {0, 100, 1000, 2000, 30'000, 128'000, 700'000})));
        return;
      default:
        break;
    }
    if (input_.ConsumeBool()) {
      network_.broken = !network_.broken;
    } else if (!network_.sent.empty()) {
      client_->on_broken(remembered().flow);
    }
  }

  const Network::Sent& remembered() {
    const auto back = input_.ConsumeIntegralInRange<size_t>(0, network_.sent.size() - 1);
    return network_.sent[network_.sent.size() - 1 - back];
  }

  // Where the network sends from: mostly right, sometimes over another set or none.
  Flow way_back(const Flow& flow) {
    if (network_.sas.empty()) return {.local_port = 5060, .remote_port = 5060};
    if (input_.ConsumeProbability<float>() < 0.8F && flow.protocol == Protocol::tcp) return flow;
    const SaSet* sa = &network_.sas.back();
    for (const SaSet& other : network_.sas) {
      if (Network::covers(other, flow) && input_.ConsumeProbability<float>() < 0.8F) sa = &other;
    }
    if (input_.ConsumeProbability<float>() < 0.05F)
      return {.local_port = 5060, .remote_port = 5060};
    if (input_.ConsumeProbability<float>() < 0.05F) {
      return {.local_port = sa->ue.port_c, .remote_port = sa->pcscf.port_s};
    }
    return {.local_port = sa->ue.port_s, .remote_port = sa->pcscf.port_c};
  }

  void deliver(const std::string& headers, const std::string& body, const Flow& flow) {
    const Result<SipMessage> message = SipMessage::parse(
        fmt::format("{}Content-Length: {}\r\n\r\n{}", headers, body.size(), body));
    if (message) client_->on_message(message.value(), flow);
  }

  std::string session() {
    const std::string_view preconditions = input_.PickValueInArray<std::string_view>(
        {"",
         "a=curr:qos local none\r\na=curr:qos remote none\r\na=des:qos mandatory local sendrecv"
         "\r\na=des:qos mandatory remote sendrecv\r\na=conf:qos remote sendrecv\r\n",
         "a=curr:qos local sendrecv\r\na=curr:qos remote sendrecv\r\na=des:qos mandatory local "
         "sendrecv\r\na=des:qos mandatory remote sendrecv\r\n"});
    const std::string_view direction = input_.PickValueInArray<std::string_view>(
        {"", "a=sendonly\r\n", "a=recvonly\r\n", "a=inactive\r\n"});
    const std::string_view codec = input_.ConsumeProbability<float>() < 0.9F ? "AMR-WB" : "G722";
    const int port = input_.ConsumeProbability<float>() < 0.9F ? 50000 : 0;
    if (input_.ConsumeProbability<float>() < 0.1F) return "";
    return fmt::format(
        "v=0\r\nc=IN IP4 10.46.0.11\r\nm=audio {} RTP/AVP 104\r\na=rtpmap:104 {}/16000\r\n{}{}",
        port, codec, preconditions, direction);
  }

  // A challenge that the SIM accepts, unless the fuzzer spoils it or runs back in time.
  std::string challenge() {
    ++challenges_;
    if (input_.ConsumeProbability<float>() < 0.9F) sqn_ += 33;
    Block rand{};
    rand.back() = static_cast<uint8_t>(challenges_);
    Sqn sqn{};
    for (size_t i = 0; i < sqn.size(); ++i) {
      sqn.at(i) = static_cast<uint8_t>(sqn_ >> (8 * (sqn.size() - 1 - i)));
    }
    const Milenage milenage(config_.k, config_.opc);
    const Sqn ak = milenage.respond(rand).ak;
    Mac mac = milenage.authenticate(rand, sqn, {0, 0}).mac_a;
    if (input_.ConsumeProbability<float>() < 0.1F) mac.front() ^= 1;
    std::vector<uint8_t> nonce(rand.begin(), rand.end());
    for (size_t i = 0; i < sqn.size(); ++i) nonce.push_back(sqn.at(i) ^ ak.at(i));
    nonce.insert(nonce.end(), 2, 0);
    nonce.insert(nonce.end(), mac.begin(), mac.end());
    std::string headers = fmt::format(
        "WWW-Authenticate: Digest realm=\"r\", nonce=\"{}\", algorithm=AKAv1-MD5, qop=\"auth\"\r\n",
        to_base64(nonce));
    if (input_.ConsumeProbability<float>() < 0.95F) {
      const uint16_t server_port =
          input_.ConsumeBool() ? 6100 : static_cast<uint16_t>(6100 + challenges_ % 64);
      headers += fmt::format(
          "Security-Server: ipsec-3gpp;prot=esp;mod=trans;spi-c={};spi-s={};port-c={};port-s={};"
          "alg=hmac-sha-1-96;ealg=null\r\n",
          1000 + 2 * challenges_, 1001 + 2 * challenges_, 5100 + challenges_ % 64, server_port);
    }
    return headers;
  }

  void answer() {
    if (network_.sent.empty()) return;
    const Network::Sent request = remembered();
    const SipMessage& m = request.message;
    if (!m.is_request() || m.method() == "ACK") return;
    const int status = input_.PickValueInArray(
        {100, 180, 183, 200, 200, 200, 200, 401, 401, 403, 420, 423, 481, 486, 487, 491, 500, 503});
    std::string text = fmt::format("SIP/2.0 {} x\r\n", status);
    for (const char* name : {"Via", "From", "Call-ID", "CSeq"}) {
      text += fmt::format("{}: {}\r\n", name, m.header_or(name, ""));
    }
    std::string to = m.header_or("To", "");
    if (tag_of(to).empty()) to += fmt::format(";tag=t{}", input_.ConsumeIntegralInRange(0, 2));
    text += "To: " + to + "\r\n";
    std::string body;
    if (status == 401) {
      text += challenge();
    } else if (status == 423) {
      text += "Min-Expires: 700000\r\n";
    } else if (m.method() == "REGISTER") {
      const std::string contact = m.header_or("Contact", "");
      const size_t end = contact.find('>');
      if (input_.ConsumeProbability<float>() < 0.95F) {
        text += fmt::format(
            "Contact: {};expires={}\r\n", contact.substr(0, end + 1),
            m.header_or("Expires", "") == "0" ? 0 : input_.PickValueInArray({60, 3240, 600'000}));
      }
    } else if (m.method() == "SUBSCRIBE") {
      text += "Expires: 1000\r\n";
    } else {
      text += "Contact: <sip:x@10.46.0.11>\r\n" + route();
      if (input_.ConsumeBool()) {
        text += fmt::format("Require: 100rel{}\r\nRSeq: {}\r\n",
                            input_.ConsumeBool() ? ", precondition" : "",
                            input_.ConsumeIntegralInRange(1, 3));
      }
      body = session();
    }
    deliver(text, body, way_back(request.flow));
  }

  std::string route() {
    if (input_.ConsumeProbability<float>() < 0.1F) return "";
    if (input_.ConsumeProbability<float>() < 0.1F)
      return "Record-Route: <sip:127.0.0.1:5061;lr>\r\n";
    return "Record-Route: <sip:10.46.0.1:6100;lr>\r\n";
  }

  void ask() {
    const std::string_view method = input_.PickValueInArray<std::string_view>(
        {"INVITE", "INVITE", "ACK", "ACK", "CANCEL", "BYE", "PRACK", "PRACK", "UPDATE", "NOTIFY",
         "NOTIFY", "MESSAGE", "INFO"});
    std::string from = "<sip:b@h>;tag=t0";
    std::string to = "<sip:a@h>";
    uint32_t number = ++cseq_;
    std::string rack = "1 1 INVITE";
    Flow flow;
    if (network_.sent.empty()) return;
    const Network::Sent known = remembered();
    const SipMessage& m = known.message;
    flow = known.flow;
    if (input_.ConsumeProbability<float>() < 0.8F && method != "MESSAGE") {
      call_id_ = m.header_or("Call-ID", "");
      if (m.is_request()) {  // we called it
        from = m.header_or("To", "");
        if (tag_of(from).empty()) from += ";tag=t0";
        to = m.header_or("From", "");
      } else {  // it called us
        from = m.header_or("From", "");
        to = method == "CANCEL" ? "<sip:a@h>" : m.header_or("To", "");
        const uint32_t invite = m.cseq().value_or(CSeq{}).number;
        rack = fmt::format("{} {} INVITE", m.header_or("RSeq", "1"), invite);
        if (method == "ACK" || method == "CANCEL") number = invite;
      }
    } else if (method == "INVITE") {
      call_id_ = fmt::format("v{}", number);
    }
    const bool same_branch = method == "ACK" || method == "CANCEL" || input_.ConsumeBool();
    const std::string branch =
        method == "INVITE" || !same_branch ? fmt::format("{}", number) : branch_;
    if (method == "INVITE") branch_ = branch;
    const std::string_view port =
        input_.PickValueInArray<std::string_view>({":6100", ":6100", ":5100", ""});
    std::string text = fmt::format(
        "{0} sip:a@10.46.0.10 SIP/2.0\r\nVia: SIP/2.0/UDP 10.46.0.1{1};branch=z9hG4bK{2}\r\n"
        "From: {3}\r\nTo: {4}\r\nCall-ID: {5}\r\nCSeq: {6} {0}\r\nContact: "
        "<sip:b@10.46.0.11>\r\n{7}",
        method, port, branch, from, to, call_id_, number, route());
    std::string body;
    if (method == "INVITE" || method == "UPDATE" || method == "PRACK") {
      text += input_.PickValueInArray<const char*>(
          {"Supported: 100rel, precondition\r\n", "Supported: 100rel\r\n", "Require: 100rel\r\n",
           "Supported: precondition\r\n", "Require: precondition\r\n", ""});
      if (method == "PRACK") text += "RAck: " + rack + "\r\n";
      if (method != "PRACK" || input_.ConsumeBool()) body = session();
    } else if (method == "NOTIFY") {
      text += input_.PickValueInArray<const char*>(
          {"Event: reg\r\nSubscription-State: active;expires=1000\r\n",
           "Event: reg\r\nSubscription-State: terminated\r\n", "Event: presence\r\n"});
      body = document();
    }
    deliver(text, body, way_back(flow));
  }

  std::string document() {
    std::string contact = "sip:other@h";
    for (const Network::Sent& s : network_.sent) {
      const auto address = parse_name_addr(s.message.header_or("Contact", "<sip:other@h>"));
      if (address) contact = address.value().uri;
    }
    return fmt::format(
        "<reginfo version=\"{}\" state=\"{}\"><registration aor=\"a\" id=\"{}\" state=\"{}\">"
        "<contact id=\"1\" state=\"{}\" "
        "event=\"{}\"><uri>{}</uri></contact></registration></reginfo>",
        version_ += input_.ConsumeIntegralInRange<uint32_t>(0, 2),
        input_.ConsumeBool() ? "full" : "partial", input_.ConsumeIntegralInRange(0, 2),
        input_.ConsumeBool() ? "active" : "terminated",
        input_.ConsumeBool() ? "active" : "terminated",
        input_.ConsumeBool() ? "deactivated" : "rejected", contact);
  }

  void command() {
    static_cast<void>(client_->execute(
        input_.PickValueInArray<std::string_view>({"register",
                                                   "register initial",
                                                   "register nc=repeat",
                                                   "register initial nonce=reuse",
                                                   "register fault=mac-failure",
                                                   "register fault=wrong-response",
                                                   "register fault=ignore-challenge",
                                                   "deregister",
                                                   "call sip:b@h",
                                                   "call sip:b@h video",
                                                   "call sip:b@h preconditions=off",
                                                   "hangup",
                                                   "hold",
                                                   "resume",
                                                   "inactive",
                                                   "reserve",
                                                   "answer",
                                                   "reject",
                                                   "media",
                                                   "sqn 000000000000",
                                                   "sqn 000000010000"})));
  }

  // The user hangs up everything, and the network says nothing any more. Three times 64 * T1 are
  // enough for an INVITE, for the ACK of its 2xx and for the BYE after that.
  void finish() {
    network_.broken = false;
    for (int i = 0; i < 4; ++i) {
      for (const int call : std::set<int>(open_calls_)) {
        static_cast<void>(client_->execute(fmt::format("hangup {}", call)));
      }
      timers_.advance_to(timers_.now() + seconds(129));
    }
    check(open_calls_.empty(), "a call never ends");
    client_.reset();
    network_.check_empty();
  }

  FuzzedDataProvider& input_;
  TimerQueue timers_{TimerQueue::Clock::time_point{}};
  const ClientConfig config_;
  Network network_;
  std::set<int> open_calls_;
  std::unique_ptr<Client> client_;
  std::string call_id_ = "v0";
  std::string branch_ = "0";
  uint32_t cseq_ = 0;
  uint32_t version_ = 0;
  unsigned challenges_ = 0;
  uint64_t sqn_ = 0;
};

}  // namespace
}  // namespace gstack::ims_client

// A call needs a hundred octets of decisions, so the inputs start at their full length.
extern "C" int LLVMFuzzerInitialize(int* argc, char*** argv) {
  static std::string option = "-len_control=0";
  static std::vector<char*> arguments(*argv, *argv + *argc);
  arguments.insert(arguments.begin() + 1, option.data());
  *argc = static_cast<int>(arguments.size());
  arguments.push_back(nullptr);
  *argv = arguments.data();
  return 0;
}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  FuzzedDataProvider input(data, size);
  gstack::ims_client::Scenario(input).run();
  return 0;
}
