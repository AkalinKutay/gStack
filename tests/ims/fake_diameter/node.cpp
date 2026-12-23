#include "tests/ims/fake_diameter/node.h"

#include <utility>

#include "tests/ims/fake_diameter/grammar.h"

namespace gstack::fake_diameter {
namespace {

constexpr uint32_t kNoStateMaintained = 1;  // Auth-Session-State: RFC 6733 8.11
constexpr std::string_view kProduct = "gstack-fake-diameter";

AvpList vendor_application(uint32_t application) {
  AvpList members;
  members.add(avp::kVendorId, kVendor3gpp).add(avp::kAuthApplicationId, application);
  return members;
}

void add_result(AvpList& avps, ResultValue result) {
  if (result.experimental) {
    AvpList members;
    members.add(avp::kVendorId, kVendor3gpp).add(avp::kExperimentalResultCode, result.code);
    avps.add(avp::kExperimentalResult, members);
  } else {
    avps.add(avp::kResultCode, result.code);
  }
}

bool offers_application(const AvpList& capabilities, uint32_t application) {
  for (const Avp* avp : capabilities.find_all(avp::kAuthApplicationId)) {
    if (AvpList().add(*avp).u32(avp::kAuthApplicationId) == application) return true;
  }
  for (const Avp* avp : capabilities.find_all(avp::kVendorSpecificApplicationId)) {
    const std::optional<AvpList> members =
        AvpList().add(*avp).group(avp::kVendorSpecificApplicationId);
    if (members && members->u32(avp::kAuthApplicationId) == application) return true;
  }
  return false;
}

}  // namespace

Node::Node(Config config, Hss hss, Transport& transport, EventLog& log)
    : config_(std::move(config)),
      hss_(std::move(hss)),
      transport_(transport),
      log_(log),
      next_identifier_(config_.first_identifier) {}

void Node::on_connect(LinkId link, Time now) { links_[link].last_received = now; }

void Node::on_message(LinkId link, const Bytes& bytes, Time now) {
  const auto found = links_.find(link);
  if (found == links_.end()) return;
  found->second.last_received = now;
  const Result<Message> message = decode(bytes);
  if (!message) {
    // RFC 6733 4.1: a message with an invalid length must be rejected; the design closes (6.5).
    close(link, message.error().message);
    return;
  }
  // The watchdog would hide everything else in the log.
  if (!message.value().is(Command::device_watchdog)) {
    // The peer of a CER is not accepted yet; the log shows who asks.
    const std::string& peer = found->second.peer;
    log_.message("received",
                 peer.empty() ? message.value().avps.text(avp::kOriginHost).value_or("") : peer,
                 message.value());
  }
  if (message.value().is_request()) {
    on_request(link, found->second, message.value());
  } else {
    on_answer(link, found->second, message.value());
  }
}

void Node::on_disconnect(LinkId link, std::string_view reason) {
  const auto found = links_.find(link);
  if (found == links_.end()) return;
  log_.write("link_down", JsonObject().add("peer", found->second.peer).add("reason", reason));
  links_.erase(found);
}

void Node::on_tick(Time now) {
  std::vector<LinkId> silent;
  for (const auto& [id, link] : links_) {
    if (now - link.last_received >= config_.idle_timeout) silent.push_back(id);
  }
  for (const LinkId id : silent) close(id, "idle timeout");
}

void Node::on_request(LinkId id, Link& link, const Message& request) {
  // RFC 6733 3: a request must not have the E bit.
  if ((request.flags & kFlagError) != 0) {
    send_protocol_error(id, link, request, result::kInvalidHeaderBits);
    return;
  }
  if (request.is(Command::capabilities_exchange)) {
    on_capabilities(id, link, request);
    return;
  }
  if (link.peer.empty()) {
    close(id, "request before the capabilities exchange");
    return;
  }
  const CommandDef* def = find_command(request.command);
  const bool served = def != nullptr && !request.is(Command::abort_session) &&
                      !request.is(Command::registration_termination);
  if (!served) {
    send_protocol_error(id, link, request, result::kCommandUnsupported);
    return;
  }
  if (request.application != def->application ||
      (def->application != kBaseApplication && def->application != link.application)) {
    send_protocol_error(id, link, request, result::kApplicationUnsupported);
    return;
  }
  // Every command of Cx and Rx is defined with PXY: TS 29.229 V17.3.0 6.1, TS 29.214 V17.6.0 5.6.
  if (def->application != kBaseApplication && (request.flags & kFlagProxiable) == 0) {
    send_protocol_error(id, link, request, result::kInvalidHeaderBits);
    return;
  }

  Answer outcome;
  const auto override = overrides_.find(def->command);
  if (std::optional<Answer> error = check_request(request)) {
    outcome = *std::move(error);
  } else if (override != overrides_.end()) {
    outcome = Answer::error(override->second);
  } else if (def->application != kBaseApplication) {
    outcome = run_application(request);
  }
  if (!outcome.result.experimental && result::is_protocol_error(outcome.result.code)) {
    send_protocol_error(id, link, request, outcome.result.code, outcome.avps);
    return;
  }

  Message answer = answer_to(request);
  if (def->application == kBaseApplication) {
    add_result(answer.avps, outcome.result);
    answer.avps.append(origin()).append(outcome.avps);
    send(id, link, answer);
    if (request.is(Command::disconnect_peer) && outcome.result.code == result::kSuccess) {
      close(id, "DPR");
    }
    return;
  }
  if (const Avp* session = request.avps.find(avp::kSessionId)) answer.avps.add(*session);
  if (def->application == kCxApplication) {
    answer.avps.add(avp::kVendorSpecificApplicationId, vendor_application(kCxApplication))
        .add(avp::kAuthSessionState, kNoStateMaintained);
  } else if (def->command == Command::aa) {
    answer.avps.add(avp::kAuthApplicationId, kRxApplication);
  }
  answer.avps.append(origin());
  add_result(answer.avps, outcome.result);
  answer.avps.append(outcome.avps);
  send(id, link, answer);
}

Answer Node::run_application(const Message& request) {
  switch (static_cast<Command>(request.command)) {
    case Command::user_authorization:
      return hss_.user_authorization(request.avps);
    case Command::multimedia_auth:
      return hss_.multimedia_auth(request.avps);
    case Command::server_assignment:
      return hss_.server_assignment(request.avps);
    case Command::location_info:
      return hss_.location_info(request.avps);
    case Command::aa:
      return pcf_.aa(request.avps);
    case Command::session_termination:
      return pcf_.session_termination(request.avps);
    default:
      return Answer::error(ResultValue::base(result::kUnableToComply));
  }
}

void Node::on_answer(LinkId id, Link& link, const Message& answer) {
  const auto request = link.pending.find(answer.hop_by_hop);
  if (request == link.pending.end() || !answer.is(request->second)) {
    // RFC 6733 3: an answer with an unknown Hop-by-Hop Identifier is discarded.
    log_.write("unexpected_answer",
               JsonObject().add("peer", link.peer).add("hop_by_hop", answer.hop_by_hop));
    return;
  }
  link.pending.erase(request);
  if (answer.is(Command::disconnect_peer)) close(id, "DPA");
}

// RFC 6733 5.3; the peers and their applications: docs/ims.md 6.5
void Node::on_capabilities(LinkId id, Link& link, const Message& request) {
  const std::string peer = request.avps.text(avp::kOriginHost).value_or("");
  const uint32_t application = application_of(peer);
  Answer outcome;
  if (std::optional<Answer> error = check_request(request)) {
    outcome = *std::move(error);
  } else if (application == 0 || request.avps.text(avp::kOriginRealm) != config_.realm) {
    outcome.result = ResultValue::base(result::kUnknownPeer);
  } else if (!offers_application(request.avps, application)) {
    outcome.result = ResultValue::base(result::kNoCommonApplication);
  }
  if (result::is_protocol_error(outcome.result.code)) {
    send_protocol_error(id, link, request, outcome.result.code, outcome.avps);
    close(id, "CER of " + peer + " refused");
    return;
  }
  Message answer = answer_to(request);
  add_result(answer.avps, outcome.result);
  // 13019 because the AAR of Kamailio has the ETSI AVP Reservation-Priority.
  answer.avps.append(origin())
      .add(avp::kHostIpAddress, address_from_ipv4(config_.address).value_or(Bytes{}))
      .add(avp::kVendorId, kVendor3gpp)
      .add(avp::kProductName, kProduct)
      .add(avp::kSupportedVendorId, kVendor3gpp)
      .add(avp::kSupportedVendorId, kVendorEtsi);
  if (application != 0) {
    answer.avps.add(avp::kVendorSpecificApplicationId, vendor_application(application));
  }
  answer.avps.append(outcome.avps);
  if (outcome.result.code != result::kSuccess) {
    send(id, link, answer);
    close(id, "CER of " + peer + " refused");
    return;
  }
  // A CSCF that restarted may be back before its old connection is noticed as lost.
  if (const LinkId old = find_link(peer); old != 0 && old != id) close(old, "replaced");
  link.peer = peer;
  link.application = application;
  send(id, link, answer);
  log_.write("link_up", JsonObject().add("peer", peer).add("application", application));
}

Result<void> Node::abort_session(std::string_view session, uint32_t abort_cause) {
  const auto known = pcf_.sessions().find(session);
  const std::string pcscf =
      known != pcf_.sessions().end() ? known->second.pcscf : "pcscf." + config_.realm;
  AvpList avps;  // TS 29.214 V17.6.0 5.6.7
  avps.add(avp::kSessionId, session)
      .append(origin())
      .add(avp::kDestinationRealm, config_.realm)
      .add(avp::kDestinationHost, pcscf)
      .add(avp::kAuthApplicationId, kRxApplication)
      .add(avp::kAbortCause, abort_cause);
  return send_request(pcscf, Command::abort_session, avps);
}

Result<void> Node::deregister(std::string_view private_identity, uint32_t reason_code,
                              std::string_view reason_info) {
  const std::string scscf = "scscf." + config_.realm;
  if (find_link(scscf) == 0) return Error{Errc::invalid_state, "no connection to " + scscf};
  const std::optional<Hss::Deregistration> deregistration =
      hss_.deregister(private_identity, reason_code, reason_info);
  if (!deregistration) return Error{Errc::not_found, "not registered"};
  AvpList avps;  // TS 29.229 V17.3.0 6.1.9
  avps.add(avp::kSessionId, config_.origin_host + ";" + std::to_string(config_.first_identifier) +
                                ";" + std::to_string(next_session_++))
      .add(avp::kVendorSpecificApplicationId, vendor_application(kCxApplication))
      .add(avp::kAuthSessionState, kNoStateMaintained)
      .append(origin())
      .add(avp::kDestinationRealm, config_.realm)
      .add(avp::kDestinationHost, deregistration->scscf_host)
      .append(deregistration->avps);
  return send_request(scscf, Command::registration_termination, avps);
}

void Node::override_answer(Command command, ResultValue result) { overrides_[command] = result; }

void Node::clear_override(Command command) { overrides_.erase(command); }

Result<void> Node::disconnect(std::string_view peer, uint32_t cause) {
  AvpList avps = origin();  // RFC 6733 5.4.1
  avps.add(avp::kDisconnectCause, cause);
  return send_request(peer, Command::disconnect_peer, avps);
}

Result<void> Node::drop(std::string_view peer) {
  const LinkId id = find_link(peer);
  if (id == 0) return Error{Errc::invalid_state, "no connection to " + std::string(peer)};
  close(id, "dropped");
  return {};
}

std::vector<std::string> Node::open_peers() const {
  std::vector<std::string> peers;
  for (const auto& [id, link] : links_) {
    if (!link.peer.empty()) peers.push_back(link.peer);
  }
  return peers;
}

AvpList Node::origin() const {
  AvpList avps;
  avps.add(avp::kOriginHost, config_.origin_host).add(avp::kOriginRealm, config_.realm);
  return avps;
}

Message Node::answer_to(const Message& request) const {
  Message answer = request;
  answer.flags = request.flags & kFlagProxiable;  // RFC 6733 6.2
  answer.avps = {};
  return answer;
}

// RFC 6733 7.2
void Node::send_protocol_error(LinkId id, const Link& link, const Message& request, uint32_t code,
                               const AvpList& failed) {
  Message answer = answer_to(request);
  answer.flags |= kFlagError;
  if (const Avp* session = request.avps.find(avp::kSessionId)) answer.avps.add(*session);
  answer.avps.append(origin()).add(avp::kResultCode, code).append(failed);
  send(id, link, answer);
}

Result<void> Node::send_request(std::string_view peer, Command command, const AvpList& avps) {
  const LinkId id = find_link(peer);
  if (id == 0) return Error{Errc::invalid_state, "no connection to " + std::string(peer)};
  Link& link = links_.at(id);
  const CommandDef* def = find_command(static_cast<uint32_t>(command));
  // The base commands are not proxiable: RFC 6733 5.3 to 5.5.
  const uint8_t flags =
      def->application == kBaseApplication ? kFlagRequest : kFlagRequest | kFlagProxiable;
  // Initialized at once: when avps is assigned to an empty list, g++ 13 warns about a null pointer
  // in the loop that destroys surplus elements, although that loop never runs.
  const Message request{.flags = flags,
                        .command = static_cast<uint32_t>(command),
                        .application = def->application,
                        .hop_by_hop = next_identifier_,
                        .end_to_end = next_identifier_,
                        .avps = avps};
  ++next_identifier_;
  link.pending.emplace(request.hop_by_hop, command);
  send(id, link, request);
  return {};
}

void Node::send(LinkId id, const Link& link, const Message& message) {
  if (!message.is(Command::device_watchdog)) log_.message("sent", link.peer, message);
  transport_.send(id, encode(message));
}

void Node::close(LinkId id, std::string_view reason) {
  transport_.close(id);
  on_disconnect(id, reason);
}

LinkId Node::find_link(std::string_view peer) const {
  for (const auto& [id, link] : links_) {
    if (!link.peer.empty() && link.peer == peer) return id;
  }
  return 0;
}

uint32_t Node::application_of(std::string_view peer) const {
  if (peer == "pcscf." + config_.realm) return kRxApplication;
  if (peer == "icscf." + config_.realm || peer == "scscf." + config_.realm) return kCxApplication;
  return 0;
}

}  // namespace gstack::fake_diameter
