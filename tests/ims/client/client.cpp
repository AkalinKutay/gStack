#include "tests/ims/client/client.h"

#include <fmt/format.h>

#include <algorithm>
#include <array>
#include <optional>
#include <utility>

#include "tests/ims/client/text.h"

namespace gstack::ims_client {
namespace {

constexpr std::string_view kHelp =
    R"(register [initial] [expires=S] [nonce=reuse|empty] [nc=increment|repeat] [fault=F]
    over the SAs if there are any; initial: unprotected
    F: ignore-challenge, mac-failure, wrong-response, wrong-ik
deregister [fault=F]
sqn HEX                    set the highest SQN that the SIM has accepted
call TARGET [video] [preconditions=on|off]
    TARGET: number as dialled, sip: or tel: URI
The following take the number of a call and default to the latest one:
answer [N]
reject [N] [STATUS]
hangup [N]                 also cancels
hold [N], resume [N], inactive [N]
reserve [N]                the dedicated QoS flow is there (call.reserve: false)
media [N]                  report RTP statistics)";

// "key=value" of a command, nothing if the word has another key.
std::optional<std::string_view> option(std::string_view word, std::string_view key) noexcept {
  if (word.size() <= key.size() || !word.starts_with(key) || word[key.size()] != '=') {
    return std::nullopt;
  }
  return word.substr(key.size() + 1);
}

std::optional<Fault> parse_fault(std::string_view name) noexcept {
  constexpr std::array<std::pair<std::string_view, Fault>, 4> kFaults{
      {{"ignore-challenge", Fault::ignore_challenge},
       {"mac-failure", Fault::mac_failure},
       {"wrong-response", Fault::wrong_response},
       {"wrong-ik", Fault::wrong_ik}}};
  const auto* it = std::ranges::find(kFaults, name, &std::pair<std::string_view, Fault>::first);
  if (it == kFaults.end()) return std::nullopt;
  return it->second;
}

Error bad_argument(std::string_view word) {
  return Error{Errc::invalid_argument, fmt::format("bad argument '{}'", word)};
}

}  // namespace

std::string dial_uri(std::string_view target, std::string_view domain) {
  if (target.starts_with("sip:") || target.starts_with("tel:")) return std::string(target);
  if (target.starts_with('+')) return fmt::format("sip:{}@{};user=phone", target, domain);
  return fmt::format("sip:{};phone-context={}@{};user=phone", target, domain, domain);
}

Client::Client(const ClientConfig& config, TimerQueue& timers, SipTransport& transport,
               SaDatabase& sas, OpenMedia open_media, EventLog::Sink events)
    : config_(config),
      timers_(timers),
      transport_(transport),
      open_media_(std::move(open_media)),
      events_(timers, std::move(events)),
      deviations_(config_.tolerate, events_),
      transactions_(
          timers, transport, config_.address, config_.pcscf, config_.timers,
          [this](const SipMessage& request, const Flow& flow) { on_request(request, flow); },
          [this](const Flow& received, const Via& via) {
            return registration_.response_flow(received, via);
          }),
      registration_(config_, timers, transport, sas, transactions_, events_, deviations_,
                    {.on_initial =
                         [this] {
                           if (config_.subscribe) subscription_.start();
                         },
                     .on_lost =
                         [this] {
                           subscription_.stop();
                           for (const auto& [id, call] : calls_) call->abandon();
                         }}),
      agent_(config_, registration_, transactions_),
      subscription_(agent_, timers, events_,
                    [this](bool again) { registration_.end_by_network(again); }) {}

Result<void> Client::start() { return transport_.open(config_.port); }

std::string_view Client::help() noexcept { return kHelp; }

Call::Context Client::call_context() {
  return {.agent = agent_, .timers = timers_, .events = events_, .open_media = open_media_};
}

void Client::on_message(const SipMessage& message, const Flow& flow) {
  const char* reason = transactions_.problem(message);
  if (reason == nullptr) reason = registration_.refusal(message, flow);
  if (reason != nullptr) {
    events_.emit("discarded", {{"reason", std::string(reason)},
                               {"message", message.first_line()},
                               {"local_port", flow.local_port},
                               {"remote_port", flow.remote_port}});
    return;
  }
  registration_.on_accepted_message(flow);
  transactions_.on_message(message, flow);
  std::erase_if(calls_, [](const auto& entry) { return entry.second->ended(); });
}

void Client::on_invalid(const std::string& reason, const Flow& flow) const {
  events_.emit("discarded", {{"reason", reason},
                             {"message", std::string()},
                             {"local_port", flow.local_port},
                             {"remote_port", flow.remote_port}});
}

void Client::on_request(const SipMessage& request, const Flow&) {
  const std::string& method = request.method();
  // RFC 3261, 8.2.2.3. A sec-agree that the P-CSCF forgot to remove shows up here (ims.md 2.3).
  if (method != "ACK" && method != "CANCEL") {
    std::string unsupported;
    for (const std::string& tag : request.list("Require")) {
      if (iequals(tag, "100rel") || iequals(tag, "precondition")) continue;
      unsupported += unsupported.empty() ? tag : ", " + tag;
    }
    if (!unsupported.empty()) {
      SipMessage response = agent_.response(request, 420, "Bad Extension");
      response.add("Unsupported", unsupported);
      transactions_.respond(request, response);
      events_.emit("request_refused", {{"method", method}, {"unsupported", unsupported}});
      return;
    }
  }
  for (const auto& [id, call] : calls_) {
    if (!call->ended() && call->owns(request)) return call->on_request(request);
  }
  if (method == "ACK") return;
  if (method == "NOTIFY" && subscription_.on_notify(request)) return;
  on_new_request(request);
}

void Client::on_new_request(const SipMessage& request) {
  const std::string& method = request.method();
  const bool in_dialog = !tag_of(request.header_or("To", "")).empty();
  if (method == "CANCEL" || in_dialog) {
    agent_.respond(request, 481, "Call/Transaction Does Not Exist");
  } else if (method == "INVITE") {
    const auto call = std::make_shared<Call>(call_context(), ++last_call_);
    calls_.emplace(call->id(), call);
    call->receive(request);
  } else if (method == "MESSAGE") {
    events_.emit("message", {{"from", request.header_or("From", "")}, {"body", request.body()}});
    agent_.respond(request, 200, "OK");
  } else if (method == "OPTIONS") {
    SipMessage response = agent_.response(request, 200, "OK");
    response.add("Allow", kAllowedMethods);
    transactions_.respond(request, response);
  } else {
    SipMessage response = agent_.response(request, 405, "Method Not Allowed");
    response.add("Allow", kAllowedMethods);
    transactions_.respond(request, response);
  }
}

Result<void> Client::execute(std::string_view line) {
  const std::vector<std::string_view> words = split(line, ' ');
  if (words.empty()) return {};
  const std::string_view name = words[0];
  if (name == "register" || name == "deregister") return execute_register(words);
  if (name == "call") return execute_call(words);
  if (name == "sqn") {
    Sqn sqn{};
    if (words.size() != 2 || !from_hex(words[1], sqn)) {
      return Error{Errc::invalid_argument, "expected 12 hexadecimal digits"};
    }
    uint64_t value = 0;
    for (const uint8_t byte : sqn) value = value << 8 | byte;
    registration_.sim().set_sqn(value);
    return {};
  }
  return execute_on_call(words);
}

Result<void> Client::execute_register(const std::vector<std::string_view>& words) {
  Registration::Order order{.remove = words[0] == "deregister"};
  for (const std::string_view word : std::span(words).subspan(1)) {
    if (word == "initial" && !order.remove) {
      order.unprotected = true;
    } else if (const auto expires = option(word, "expires"); expires && !order.remove) {
      order.expires_s = parse_number<uint32_t>(*expires);
      if (!order.expires_s) return bad_argument(word);
    } else if (word == "nonce=reuse" || word == "nonce=empty") {
      order.reuse_nonce = word == "nonce=reuse";
    } else if (word == "nc=increment" || word == "nc=repeat") {
      order.nonce_count = word == "nc=repeat" ? NonceCount::repeat : NonceCount::increment;
    } else if (const auto fault = option(word, "fault"); fault && parse_fault(*fault)) {
      order.fault = *parse_fault(*fault);
    } else {
      return bad_argument(word);
    }
  }
  if (order.remove) end_calls();
  return registration_.start(order);
}

// All dialogs end before the registration does (TS 24.229, 5.1.1.6.1).
void Client::end_calls() {
  for (const auto& [id, call] : calls_) {
    if (!call->hang_up()) call->abandon();
  }
}

Result<void> Client::execute_call(const std::vector<std::string_view>& words) {
  if (words.size() < 2) return Error{Errc::invalid_argument, "whom to call?"};
  if (!registration_.registered()) return Error{Errc::invalid_state, "not registered"};
  Call::Options options;
  for (const std::string_view word : std::span(words).subspan(2)) {
    if (word == "video") {
      options.video = true;
    } else if (word == "preconditions=on" || word == "preconditions=off") {
      options.preconditions = word == "preconditions=on";
    } else {
      return bad_argument(word);
    }
  }
  const auto call = std::make_shared<Call>(call_context(), ++last_call_);
  if (Result<void> dialled = call->dial(dial_uri(words[1], config_.domain), options); !dialled) {
    return dialled;
  }
  calls_.emplace(call->id(), call);
  return {};
}

Result<std::shared_ptr<Call>> Client::find_call(std::string_view number) const {
  const int64_t id = number.empty() ? last_call_ : parse_number<int64_t>(number).value_or(0);
  const auto it = calls_.find(id);
  if (it == calls_.end() || it->second->ended()) return Error{Errc::not_found, "no such call"};
  return it->second;
}

Result<void> Client::execute_on_call(const std::vector<std::string_view>& words) {
  const std::string_view name = words[0];
  constexpr std::array<std::string_view, 8> kNames{"answer", "reject",   "hangup",  "hold",
                                                   "resume", "inactive", "reserve", "media"};
  if (std::ranges::find(kNames, name) == kNames.end()) {
    return Error{Errc::invalid_argument, fmt::format("unknown command '{}'", name)};
  }
  if (words.size() > (name == "reject" ? 3U : 2U)) return bad_argument(words.back());
  const Result<std::shared_ptr<Call>> found = find_call(words.size() > 1 ? words[1] : "");
  if (!found) return found.error();
  Call& call = *found.value();
  if (name == "answer") return call.answer();
  if (name == "hangup") return call.hang_up();
  if (name == "hold") return call.change_direction(Direction::sendonly);
  if (name == "resume") return call.change_direction(Direction::sendrecv);
  if (name == "inactive") return call.change_direction(Direction::inactive);
  if (name == "reserve") return call.report_resources();
  if (name == "media") return call.report_media();
  const auto status = parse_number<int>(words.size() > 2 ? words[2] : "486");
  if (!status || *status < 300 || *status > 699) return bad_argument(words.back());
  return call.reject(*status);
}

}  // namespace gstack::ims_client
