#include "tests/ims/client/transactions.h"

#include <fmt/format.h>

#include <algorithm>
#include <optional>
#include <string_view>
#include <utility>

#include "tests/ims/client/text.h"

namespace gstack::ims_client {
namespace {

constexpr std::string_view kMagicCookie = "z9hG4bK";

std::string client_key(std::string_view branch, std::string_view method) {
  return fmt::format("{} {}", branch, method);
}

std::optional<std::string> client_key(const SipMessage& response) {
  const Result<Via> via = parse_via(response.header_or("Via", ""));
  const std::optional<CSeq> cseq = response.cseq();
  const std::string* branch = via ? find_param(via.value().params, "branch") : nullptr;
  if (branch == nullptr || !cseq) return std::nullopt;
  return client_key(*branch, cseq->method);
}

// An ACK for a non-2xx final response belongs to the transaction of its INVITE.
std::optional<std::string> server_key(const SipMessage& request) {
  const Result<Via> via = parse_via(request.header_or("Via", ""));
  const std::string* branch = via ? find_param(via.value().params, "branch") : nullptr;
  if (branch == nullptr) return std::nullopt;
  const std::string method = request.method() == "ACK" ? "INVITE" : request.method();
  return fmt::format("{} {}:{} {}", *branch, via.value().host, via.value().port, method);
}

}  // namespace

struct Transactions::ClientTransaction {
  explicit ClientTransaction(TimerQueue& queue) : resend(queue), end(queue) {}

  SipMessage request;  // with Via, for CANCEL and for ACK to a non-2xx
  std::string text;
  Flow flow;
  OnResponse on_response;
  bool invite = false;
  bool provisional = false;
  bool completed = false;  // non-2xx final response received
  bool accepted = false;   // 2xx to INVITE received
  bool cancelled = false;
  std::string ack;
  std::chrono::milliseconds interval{0};
  Timer resend;
  Timer end;
};

struct Transactions::ServerTransaction {
  explicit ServerTransaction(TimerQueue& queue) : resend(queue), end(queue) {}

  std::optional<Flow> flow;  // of the responses; nothing if there is no way for them
  bool invite = false;
  int status = 0;  // of the last response
  std::string response;
  std::chrono::milliseconds interval{0};
  Timer resend;
  Timer end;
};

Transactions::Transactions(TimerQueue& timers, SipTransport& transport, std::string local_address,
                           std::string peer_address, const SipTimers& times, OnRequest on_request,
                           RouteResponse route_response)
    : timers_(timers),
      transport_(transport),
      local_address_(std::move(local_address)),
      peer_address_(std::move(peer_address)),
      times_(times),
      on_request_(std::move(on_request)),
      route_response_(std::move(route_response)) {}

Transactions::~Transactions() = default;

std::string Transactions::via(const Flow& flow, uint16_t sent_by, std::string_view branch) const {
  // rport only where the response comes back to the sending port (TS 24.229, 5.1.1.2.1 d).
  const bool same_port = flow.protocol == Protocol::udp && flow.local_port == sent_by;
  return fmt::format("SIP/2.0/{} {}:{};branch={}{}", flow.protocol == Protocol::udp ? "UDP" : "TCP",
                     local_address_, sent_by, branch, same_port ? ";rport" : "");
}

std::string Transactions::send(SipMessage request, const Flow& flow, uint16_t sent_by,
                               OnResponse on_response) {
  std::string branch = fmt::format("{}{}", kMagicCookie, random_token());
  request.add_first("Via", via(flow, sent_by, branch));

  const std::string key = client_key(branch, request.method());
  ClientTransaction& transaction =
      *clients_.emplace(key, std::make_unique<ClientTransaction>(timers_)).first->second;
  transaction.text = request.to_string();
  transaction.flow = flow;
  transaction.on_response = std::move(on_response);
  transaction.invite = request.method() == "INVITE";
  transaction.request = std::move(request);
  transaction.interval = times_.t1;
  transaction.end.start(times_.timeout(), [this, key] { fail(key); });

  if (!transport_.send(flow, transaction.text)) {
    // Reported later, so that the caller sees one order of events for every failure.
    transaction.end.start({}, [this, key] { fail(key); });
  } else if (flow.protocol == Protocol::udp) {
    transaction.resend.start(transaction.interval,
                             [this, &transaction] { retransmit(transaction); });
  }
  return branch;
}

std::string Transactions::refuse(OnResponse on_response) {
  std::string branch = fmt::format("{}{}", kMagicCookie, random_token());
  const std::string key = client_key(branch, "");
  ClientTransaction& transaction =
      *clients_.emplace(key, std::make_unique<ClientTransaction>(timers_)).first->second;
  transaction.on_response = std::move(on_response);
  transaction.end.start({}, [this, key] { fail(key); });
  return branch;
}

void Transactions::retransmit(ClientTransaction& transaction) {
  // The result does not matter: the next repetition or the timeout follows anyway.
  static_cast<void>(transport_.send(transaction.flow, transaction.text));
  transaction.interval *= 2;
  if (!transaction.invite) {
    transaction.interval =
        transaction.provisional ? times_.t2 : std::min(transaction.interval, times_.t2);
  }
  transaction.resend.start(transaction.interval, [this, &transaction] { retransmit(transaction); });
}

void Transactions::fail(const std::string& key) {
  auto node = clients_.extract(key);
  if (!node.empty()) node.mapped()->on_response(nullptr);
}

void Transactions::cancel(const std::string& invite_branch, std::string_view reason) {
  const auto it = clients_.find(client_key(invite_branch, "INVITE"));
  if (it == clients_.end()) return;
  ClientTransaction& invite = *it->second;
  if (invite.completed || invite.accepted) return;
  invite.cancelled = true;
  invite.end.start(times_.timeout(), [this, k = it->first] { fail(k); });
  SipMessage request = SipMessage::request("CANCEL", invite.request.uri());
  for (const std::string_view name : {"Via", "Max-Forwards", "Route", "From", "To", "Call-ID"}) {
    for (const std::string& value : invite.request.headers(name)) request.add(name, value);
  }
  request.add("CSeq", fmt::format("{} CANCEL", invite.request.cseq().value_or(CSeq{}).number));
  request.add("Reason", reason);

  const std::string key = client_key(invite_branch, "CANCEL");
  auto transaction = std::make_unique<ClientTransaction>(timers_);
  transaction->text = request.to_string();
  transaction->flow = invite.flow;
  transaction->on_response = [](const SipMessage*) {};  // the INVITE gets the final answer
  transaction->request = std::move(request);
  transaction->interval = times_.t1;
  transaction->end.start(times_.timeout(), [this, key] { fail(key); });
  if (transport_.send(transaction->flow, transaction->text) &&
      transaction->flow.protocol == Protocol::udp) {
    transaction->resend.start(transaction->interval,
                              [this, t = transaction.get()] { retransmit(*t); });
  }
  clients_.insert_or_assign(key, std::move(transaction));
}

void Transactions::send_ack(SipMessage ack, const Flow& flow, uint16_t sent_by) {
  ack.add_first("Via", via(flow, sent_by, fmt::format("{}{}", kMagicCookie, random_token())));
  static_cast<void>(transport_.send(flow, ack.to_string()));  // a lost ACK brings the 2xx again
}

void Transactions::respond(const SipMessage& request, const SipMessage& response) {
  const std::optional<std::string> key = server_key(request);
  const auto it = key ? servers_.find(*key) : servers_.end();
  if (it == servers_.end()) return;
  ServerTransaction& transaction = *it->second;
  if (transaction.status >= 200) return;  // the first final response stands
  transaction.status = response.status();
  transaction.response = response.to_string();
  transaction.interval = times_.t1;
  transmit(transaction, it->first);
}

void Transactions::repeat_response(const SipMessage& request) {
  const std::optional<std::string> key = server_key(request);
  const auto it = key ? servers_.find(*key) : servers_.end();
  if (it != servers_.end() && it->second->flow) {
    static_cast<void>(transport_.send(*it->second->flow, it->second->response));
  }
}

void Transactions::transmit(ServerTransaction& transaction, const std::string& key) {
  if (transaction.flow) {
    static_cast<void>(transport_.send(*transaction.flow, transaction.response));
  }
  if (transaction.status < 200) return;
  if (!transaction.end.running()) {
    // Timer H, L or J: until then the ACK or a repeated request may still arrive.
    transaction.end.start(times_.timeout(), [this, key] { servers_.erase(key); });
  }
  if (transaction.invite && transaction.status >= 300 && transaction.flow &&
      transaction.flow->protocol == Protocol::udp) {  // timer G
    transaction.resend.start(transaction.interval, [this, &transaction, key] {
      transaction.interval = std::min(transaction.interval * 2, times_.t2);
      transmit(transaction, key);
    });
  }
}

const char* Transactions::problem(const SipMessage& message) const {
  if (message.is_request()) return server_key(message) ? nullptr : "request without a usable Via";
  const std::vector<std::string> vias = message.headers("Via");
  if (vias.size() > 1) return "response with more than one Via";  // RFC 3261, 8.1.3.3
  const std::optional<std::string> key = client_key(message);
  const auto it = key ? clients_.find(*key) : clients_.end();
  if (it == clients_.end()) return nullptr;  // a late repetition
  const Result<Via> got = parse_via(vias.front());
  const Result<Via> sent = parse_via(it->second->request.header_or("Via", ""));
  const bool ours = got && sent && iequals(got.value().host, sent.value().host) &&
                    got.value().port == sent.value().port;
  return ours ? nullptr : "response for another sender";  // 18.1.2
}

void Transactions::on_message(const SipMessage& message, const Flow& flow) {
  if (message.is_request()) {
    on_new_request(message, flow);
  } else {
    on_response(message);
  }
}

void Transactions::on_new_request(const SipMessage& request, const Flow& flow) {
  const std::optional<std::string> key = server_key(request);
  if (!key) return;  // no answer is possible without a Via
  const bool ack = request.method() == "ACK";
  const auto it = servers_.find(*key);
  // An ACK to a 2xx is new to this layer, even if the peer wrongly reuses the branch of the INVITE.
  const bool ack_to_2xx = ack && (it == servers_.end() || it->second->status < 300);
  if (it != servers_.end() && !ack_to_2xx) {
    ServerTransaction& transaction = *it->second;
    if (!ack) {
      // After a 2xx only the caller repeats it (RFC 6026, 7.1).
      const bool accepted =
          transaction.invite && transaction.status >= 200 && transaction.status < 300;
      if (transaction.status != 0 && transaction.flow && !accepted) {
        static_cast<void>(transport_.send(*transaction.flow, transaction.response));
      }
    } else {
      transaction.resend.stop();
      transaction.end.start(times_.t4, [this, k = *key] { servers_.erase(k); });  // timer I
    }
    return;
  }
  if (ack) return on_request_(request, flow);
  const Via via = parse_via(request.header_or("Via", "")).value();  // server_key() has read it
  auto transaction = std::make_unique<ServerTransaction>(timers_);
  transaction->flow = route_response_(flow, via);
  transaction->invite = request.method() == "INVITE";
  servers_.emplace(*key, std::move(transaction));
  SipMessage received = request;
  if (via.host != peer_address_) {  // the responses copy it (RFC 3261, 18.2.1)
    received.set("Via", fmt::format("{};received={}", request.header_or("Via", ""), peer_address_));
  }
  on_request_(received, flow);
}

void Transactions::on_response(const SipMessage& response) {
  const std::optional<std::string> key = client_key(response);
  const auto it = key ? clients_.find(*key) : clients_.end();
  if (it == clients_.end()) return;
  ClientTransaction& transaction = *it->second;
  const bool datagram = transaction.flow.protocol == Protocol::udp;

  if (response.status() < 200) {
    if (transaction.completed || transaction.accepted) return;
    transaction.provisional = true;
    if (transaction.invite) {
      transaction.resend.stop();
      if (!transaction.cancelled) transaction.end.stop();  // it may ring as long as it likes
    }
    const OnResponse callback = transaction.on_response;
    callback(&response);
    return;
  }

  transaction.resend.stop();
  if (!transaction.invite) {
    if (transaction.completed) return;
    transaction.completed = true;
    const OnResponse callback = std::move(transaction.on_response);
    transaction.on_response = [](const SipMessage*) {};
    // Timer K absorbs repetitions.
    transaction.end.start(datagram ? times_.t4 : std::chrono::milliseconds{0},
                          [this, k = *key] { clients_.erase(k); });
    callback(&response);
    return;
  }

  if (response.status() < 300) {
    if (transaction.completed) return;
    if (!transaction.accepted) {
      transaction.accepted = true;
      transaction.end.start(times_.timeout(), [this, k = *key] { clients_.erase(k); });  // timer M
    }
    const OnResponse callback = transaction.on_response;
    callback(&response);
    return;
  }

  if (transaction.accepted) return;
  if (transaction.completed) {
    static_cast<void>(transport_.send(transaction.flow, transaction.ack));
    return;
  }
  transaction.completed = true;
  // RFC 3261, 17.1.1.3: same branch and route, To of the response.
  const SipMessage& invite = transaction.request;
  SipMessage ack = SipMessage::request("ACK", invite.uri());
  ack.add("Via", invite.header_or("Via", ""));
  for (const std::string_view name : {"Max-Forwards", "Route", "From"}) {
    for (const std::string& value : invite.headers(name)) ack.add(name, value);
  }
  ack.add("To", response.header_or("To", ""));
  ack.add("Call-ID", invite.header_or("Call-ID", ""));
  ack.add("CSeq", fmt::format("{} ACK", invite.cseq().value_or(CSeq{}).number));
  transaction.ack = ack.to_string();
  static_cast<void>(transport_.send(transaction.flow, transaction.ack));
  const OnResponse callback = std::move(transaction.on_response);
  transaction.on_response = [](const SipMessage*) {};
  transaction.end.start(datagram ? times_.timeout() : std::chrono::milliseconds{0},
                        [this, k = *key] { clients_.erase(k); });  // timer D
  callback(&response);
}

void Transactions::on_broken(const Flow& flow) {
  for (const auto& [key, transaction] : clients_) {
    // After a 1xx the final response may come on a new connection.
    const bool waiting =
        !transaction->completed && !transaction->accepted && !transaction->provisional;
    if (transaction->flow == flow && waiting) {
      transaction->end.start({}, [this, k = key] { fail(k); });
    }
  }
}

void Transactions::abandon(uint16_t local_port, uint16_t remote_port) {
  const auto matches = [&](const Flow& flow) {
    return flow.local_port == local_port && flow.remote_port == remote_port;
  };
  for (const auto& [key, transaction] : clients_) {
    if (!matches(transaction->flow)) continue;
    transaction->resend.stop();
    if (!transaction->completed && !transaction->accepted) {
      transaction->end.start({}, [this, k = key] { fail(k); });
    }
  }
  std::erase_if(servers_, [&](const auto& entry) {
    return entry.second->flow && matches(*entry.second->flow);
  });
}

const Flow* Transactions::flow_of(const SipMessage& response) const {
  const std::optional<std::string> key = client_key(response);
  const auto it = key ? clients_.find(*key) : clients_.end();
  return it == clients_.end() ? nullptr : &it->second->flow;
}

bool Transactions::uses(uint16_t local_port, uint16_t remote_port) const noexcept {
  const auto matches = [&](const Flow& flow) {
    return flow.local_port == local_port && flow.remote_port == remote_port;
  };
  return std::ranges::any_of(clients_,
                             [&](const auto& entry) {
                               const ClientTransaction& t = *entry.second;
                               return !t.completed && !t.accepted && matches(t.flow);
                             }) ||
         std::ranges::any_of(servers_, [&](const auto& entry) {
           return entry.second->status < 200 && entry.second->flow && matches(*entry.second->flow);
         });
}

}  // namespace gstack::ims_client
