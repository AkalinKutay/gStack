#include "tests/ims/client/call.h"

#include <fmt/format.h>

#include <algorithm>
#include <array>
#include <utility>
#include <vector>

#include "tests/ims/client/text.h"

namespace gstack::ims_client {
namespace {

using std::chrono::milliseconds;

constexpr uint8_t kFirstDynamicPayloadType = 96;
constexpr uint32_t kRtcpSenderBandwidth_bps = 600;     // at most 8000 (TS 26.114, 7.3.1)
constexpr uint32_t kRtcpReceiverBandwidth_bps = 2000;  // at most 6000

std::string_view reason_phrase(int status) noexcept {
  constexpr std::array<std::pair<int, std::string_view>, 7> kPhrases{
      {{420, "Bad Extension"},
       {421, "Extension Required"},
       {480, "Temporarily Unavailable"},
       {486, "Busy Here"},
       {488, "Not Acceptable Here"},
       {580, "Precondition Failure"},
       {603, "Decline"}}};
  const auto* it = std::ranges::find(kPhrases, status, &std::pair<int, std::string_view>::first);
  return it != kPhrases.end() ? it->second : "Rejected";
}

std::string telephone_event(uint32_t clock_hz) {
  return fmt::format("telephone-event/{}", clock_hz);
}

Error not_now(std::string_view what) {
  return Error{Errc::invalid_state, fmt::format("the call cannot be {} now", what)};
}

// Every media line stays, the ones we do not use with port 0 (RFC 3264, 6).
std::vector<SessionDescription::OtherMedia> refused(
    std::vector<SessionDescription::OtherMedia> lines) {
  for (auto& media : lines) media.port = 0;
  return lines;
}

}  // namespace

Call::Call(const Context& context, int64_t id)
    : context_(context),
      id_(id),
      session_id_(random_u32()),
      repeat_(context.timers),
      give_up_(context.timers),
      reservation_(context.timers),
      pick_up_(context.timers) {}

// ---------------------------------------------------------------------------------------------
// Session descriptions

std::vector<PayloadType> Call::offered_types() const {
  std::vector<PayloadType> types;
  uint8_t number = kFirstDynamicPayloadType;
  for (const CodecProfile* codec : config().codecs) {
    types.push_back({.number = number++,
                     .encoding = fmt::format("{}/{}/1", codec->name, codec->clock_hz),
                     .fmtp = std::string(codec->fmtp)});
  }
  for (const uint32_t clock_hz : {16000U, 8000U}) {
    if (std::ranges::any_of(config().codecs,
                            [&](const CodecProfile* c) { return c->clock_hz == clock_hz; })) {
      types.push_back({.number = number++, .encoding = telephone_event(clock_hz), .fmtp = "0-15"});
    }
  }
  return types;
}

SessionDescription Call::describe(const Leg& leg, Direction direction) {
  using Lines = std::vector<SessionDescription::OtherMedia>;
  SessionDescription sdp{
      .session_id = session_id_,
      .version = ++session_version_,
      .address = config().address,
      .before_audio = leg.remote ? refused(leg.remote->before_audio) : Lines{},
      .audio = {},
      .after_audio = leg.remote ? refused(leg.remote->after_audio) : Lines{},
  };
  AudioMedia& audio = sdp.audio;
  audio.port = media_->port();
  audio.rtcp_port = static_cast<uint16_t>(audio.port + 1);
  audio.payload_types = leg.agreed.empty() ? offered_types() : leg.agreed;
  audio.rtcp_sender_bps = kRtcpSenderBandwidth_bps;
  audio.rtcp_receiver_bps = kRtcpReceiverBandwidth_bps;
  audio.direction = direction;
  if (leg.codec.profile != nullptr) {
    audio.bandwidth_kbps = leg.codec.profile->bandwidth_kbps;
  } else {
    for (const CodecProfile* codec : config().codecs) {
      audio.bandwidth_kbps = std::max(audio.bandwidth_kbps, codec->bandwidth_kbps);
    }
  }
  if (leg.preconditions) {
    // A called side may only raise the strength for the other segment (RFC 3312, 5.1.2), and asks
    // to be told about it while it is not met (TS 24.229, 6.1.3).
    const bool first_offer = caller_ && !leg.remote;
    audio.preconditions = Preconditions{.local_ready = local_ready_,
                                        .remote_ready = leg.remote_ready,
                                        .remote_strength = first_offer ? "optional" : "mandatory",
                                        .confirm_remote = !caller_ && !leg.remote_ready};
  }
  return sdp;
}

// Takes over the other side's description; false if there is no usable audio in it.
bool Call::agree(const SessionDescription& remote, Leg& leg) {
  const std::optional<ChosenCodec> codec = choose_codec(remote.audio, config().codecs);
  if (!codec || remote.audio.port == 0) return false;
  leg.remote = remote;
  leg.codec = *codec;
  leg.agreed = {{.number = codec->payload_type.number,
                 .encoding = codec->payload_type.encoding,
                 .fmtp = std::string(codec->profile->fmtp)}};
  for (const PayloadType& type : remote.audio.payload_types) {
    if (iequals(type.encoding, telephone_event(codec->profile->clock_hz))) {
      leg.agreed.push_back(type);
      break;
    }
  }
  if (remote.audio.preconditions) leg.remote_ready = remote.audio.preconditions->local_ready;
  return true;
}

void Call::add_contact(SipMessage& message) const {
  message.add("Contact", fmt::format("<{}>;{}", context_.agent.registration().outbound().contact,
                                     kSpeechFeatures));
}

// ---------------------------------------------------------------------------------------------
// Calling side

Result<void> Call::dial(const std::string& uri, const Options& options) {
  caller_ = true;
  Result<std::unique_ptr<Media>> media = context_.open_media();
  if (!media) return media.error();
  media_ = std::move(media).value();

  const Outbound out = context_.agent.registration().outbound();
  offered_preconditions_ = options.preconditions.value_or(config().preconditions);
  Leg& leg = legs_.emplace_back();
  leg.dialog = Dialog::outgoing(out.public_id, uri, out.route, config().address);
  leg.preconditions = offered_preconditions_;
  SipMessage invite = context_.agent.request("INVITE", leg.dialog);
  invite_cseq_ = leg.dialog.local_cseq;
  add_contact(invite);
  invite.add("P-Preferred-Identity", fmt::format("<{}>", out.public_id));
  invite.add("P-Preferred-Service", "urn:urn-7:3gpp-service.ims.icsi.mmtel");
  invite.add("Accept-Contact", fmt::format("*;{}", kSpeechFeatures));
  invite.add("Accept", "application/sdp, application/3gpp-ims+xml");
  invite.add("Allow", kAllowedMethods);
  invite.add("Supported", offered_preconditions_ ? "100rel, precondition" : "100rel");
  SessionDescription offer = describe(leg, direction_);
  if (options.video) {
    offer.after_audio.push_back({.type = "video",
                                 .port = static_cast<uint16_t>(media_->port() + 2),
                                 .protocol = "RTP/AVP",
                                 .formats = "113",
                                 .attributes = "b=AS:600\r\na=rtpmap:113 H264/90000\r\n"});
  }
  invite.set_body("application/sdp", to_string(offer));
  context_.events.emit("calling", {{"call", id_},
                                   {"uri", uri},
                                   {"call_id", leg.dialog.call_id},
                                   {"preconditions", offered_preconditions_}});
  invite_branch_ =
      context_.agent.send(std::move(invite), [self = weak_from_this()](const SipMessage* response) {
        if (const auto call = self.lock()) call->on_invite_response(response);
      });
  return {};
}

Call::Leg& Call::leg_for(const SipMessage& response) {
  const std::string tag = tag_of(response.header_or("To", ""));
  for (Leg& leg : legs_) {
    if (leg.dialog.remote_tag == tag) return leg;
  }
  if (!legs_.front().dialog.remote_tag.empty()) {  // forked: another device answers too
    Leg& leg = legs_.emplace_back();
    leg.dialog = legs_.front().dialog;
    leg.preconditions = offered_preconditions_;
    leg.dialog.establish(response);
    return leg;
  }
  legs_.front().dialog.establish(response);
  return legs_.front();
}

void Call::on_invite_response(const SipMessage* response) {
  if (state_ == State::ended) return;
  if (response == nullptr) {
    return cancelled_ ? end("local", 0, "no final response after CANCEL")
                      : end("timeout", 0, "no response to INVITE");
  }
  const int status = response->status();
  if (status < 200) {
    if (!std::exchange(provisional_, true) && cancelled_) {
      context_.agent.transactions().cancel(invite_branch_, "RELEASE_CAUSE;cause=1");
    }
    if (tag_of(response->header_or("To", "")).empty()) return;  // no dialog, e.g. 100
    on_provisional(*response, leg_for(*response));
  } else if (status < 300) {
    on_accepted(*response);
  } else {
    end(cancelled_ ? "local" : "remote", status, response->header_or("Reason", response->reason()));
  }
}

void Call::on_provisional(const SipMessage& response, Leg& leg) {
  if (response.lists_token("Require", "100rel")) {
    const auto rseq = parse_number<uint32_t>(response.header_or("RSeq", ""));
    // Repeated or out of order (RFC 3262, 4).
    if (!rseq || (leg.last_rseq != 0 && *rseq != leg.last_rseq + 1)) return;
    leg.last_rseq = *rseq;
    if (!take_answer(response, leg)) return;
    send_prack(leg, *rseq, invite_cseq_, true);
  }
  context_.events.emit("progress", {{"call", id_},
                                    {"status", response.status()},
                                    {"preconditions", leg.preconditions && leg.remote}});
  if (response.status() == 180 && state_ == State::setup) {
    state_ = State::ringing;
    context_.events.emit("ringing", {{"call", id_}});
  }
}

void Call::send_prack(Leg& leg, uint32_t rseq, uint32_t cseq, bool of_invite) {
  SipMessage prack = context_.agent.request("PRACK", leg.dialog);
  prack.add("RAck", fmt::format("{} {} INVITE", rseq, cseq));
  context_.agent.send(std::move(prack),
                      [self = weak_from_this(), &leg, of_invite](const SipMessage* response) {
                        const auto call = self.lock();
                        if (!call || response == nullptr || response->status() < 200) return;
                        if (response->status() >= 300 || !of_invite) return;
                        leg.acknowledged = true;
                        call->confirm_resources(leg);
                      });
}

// False if the call cannot go on with the answer in this response.
bool Call::take_answer(const SipMessage& response, Leg& leg) {
  if (leg.remote || response.body().empty()) return true;
  const Result<SessionDescription> answer = parse_sdp(response.body());
  // The called side decides whether preconditions are used (TS 24.229, 5.1.3.1).
  leg.preconditions = leg.preconditions && response.lists_token("Require", "precondition") &&
                      answer && answer.value().audio.preconditions;
  if (!answer || !agree(answer.value(), leg)) {
    context_.events.emit("answer_unusable", {{"call", id_}, {"body", response.body()}});
    if (state_ != State::established) static_cast<void>(hang_up());
    return false;
  }
  if (active_ == nullptr) active_ = &leg;
  reserve_resources();
  return true;
}

// Tells the called side that our resources are there (TS 24.229, 5.1.3.1 and 6.1.2).
void Call::confirm_resources(Leg& leg) {
  const bool possible = leg.preconditions && leg.acknowledged && local_ready_ && !leg.confirmed;
  if (!possible || cancelled_ || (state_ != State::setup && state_ != State::ringing)) return;
  leg.confirmed = true;
  send_reoffer("UPDATE", leg, direction_);
}

void Call::on_accepted(const SipMessage& response) {
  Leg& leg = leg_for(response);
  const bool first = state_ == State::setup || state_ == State::ringing;
  if (first) leg.dialog.establish(response);  // the 2xx sets the final route (RFC 3261, 13.2.2.4)
  context_.agent.send_ack(context_.agent.ack(leg.dialog, invite_cseq_));
  if (!first) {
    if (&leg != active_ && !std::exchange(leg.confirmed, true)) {  // a second device answered
      context_.agent.send(context_.agent.request("BYE", leg.dialog), [](const SipMessage*) {});
    }
    return;
  }
  state_ = State::established;
  active_ = &leg;
  const bool usable = take_answer(response, leg) && leg.remote;
  if (cancelled_ || !usable) return send_bye(1, "User ends call");
  establish();
}

// ---------------------------------------------------------------------------------------------
// Called side

SipMessage Call::invite_response(int status, std::string_view reason) const {
  SipMessage response = SipMessage::response_to(*invite_, status, reason);
  if (tag_of(response.header_or("To", "")).empty()) {
    response.set("To", fmt::format("{};tag={}", response.header_or("To", ""),
                                   legs_.front().dialog.local_tag));
  }
  for (const std::string& route : invite_->headers("Record-Route")) {
    response.add("Record-Route", route);
  }
  add_contact(response);
  response.add("Allow", kAllowedMethods);
  return response;
}

void Call::refuse(const SipMessage& invite, int status, std::string_view reason, bool with_codecs) {
  SipMessage response = SipMessage::response_to(invite, status, reason);
  if (tag_of(response.header_or("To", "")).empty()) {
    response.set("To", fmt::format("{};tag={}", response.header_or("To", ""),
                                   legs_.front().dialog.local_tag));
  }
  if (status == 420) response.add("Unsupported", "precondition");
  if (status == 421) response.add("Require", "100rel");
  if (with_codecs && media_) {  // what we could accept (TS 24.229, 6.1.3)
    response.set_body("application/sdp", to_string(describe(Leg{}, Direction::sendrecv)));
  }
  context_.agent.transactions().respond(invite, response);
}

void Call::receive(const SipMessage& invite) {
  invite_ = invite;
  Leg& leg = legs_.emplace_back();
  active_ = &leg;
  leg.dialog = Dialog::incoming(invite);
  context_.agent.transactions().respond(invite, SipMessage::response_to(invite, 100, "Trying"));

  const bool required = invite.lists_token("Require", "precondition");
  const bool supported = required || invite.lists_token("Supported", "precondition");
  always_reliable_ = invite.lists_token("Require", "100rel");
  reliable_ = always_reliable_ || invite.lists_token("Supported", "100rel");
  Result<std::unique_ptr<Media>> media = context_.open_media();
  if (media) media_ = std::move(media).value();
  const Result<SessionDescription> offer = parse_sdp(invite.body());
  int problem = 0;
  if (!media_) {
    problem = 500;
  } else if (required && !config().preconditions) {
    problem = 420;
  } else if (required && !reliable_) {
    problem = 421;  // the caller must support both (RFC 3312, 11)
  } else if (!offer || !agree(offer.value(), leg)) {
    problem = 488;
  }
  if (problem != 0) {
    const std::string_view reason =
        problem == 500 ? "Server Internal Error" : reason_phrase(problem);
    refuse(invite, problem, reason, problem == 488);
    return end("local", problem,
               problem == 488 && !offer ? offer.error().message : std::string(reason));
  }

  // Preconditions work only with a reliable answer; without one the call goes on without them.
  leg.preconditions =
      supported && reliable_ && config().preconditions && offer.value().audio.preconditions;
  context_.events.emit("incoming", {{"call", id_},
                                    {"from", leg.dialog.remote_uri},
                                    {"call_id", leg.dialog.call_id},
                                    {"codec", std::string(leg.codec.profile->name)},
                                    {"preconditions", leg.preconditions}});
  if (supported && !reliable_ && offer.value().audio.preconditions) {  // against RFC 3312, 11
    context_.events.emit("precondition_without_100rel", {{"call", id_}});
  }
  if (reliable_) {
    SipMessage progress = invite_response(183, "Session Progress");
    rseq_ = random_u32() % 1000;
    if (leg.preconditions) progress.add("Require", "precondition");
    progress.set_body(
        "application/sdp",
        to_string(describe(leg, common(reversed(leg.remote->audio.direction), direction_))));
    send_reliably(std::move(progress));
  }
  reserve_resources();
  alert_if_ready();
}

void Call::send_reliably(SipMessage response) {
  response.add("Require", "100rel");
  response.add("RSeq", fmt::format("{}", ++rseq_));
  awaiting_prack_ = true;
  context_.agent.transactions().respond(*invite_, response);
  repeat_until_confirmed(&Call::no_prack);
}

void Call::on_prack(const SipMessage& request, Leg& leg) {
  const std::string expected =
      invite_ ? fmt::format("{} {} INVITE", rseq_, invite_->cseq().value_or(CSeq{}).number) : "";
  if (!awaiting_prack_ || request.header_or("RAck", "") != expected) {
    return context_.agent.respond(request, 481, "Call/Transaction Does Not Exist");
  }
  awaiting_prack_ = false;
  if (state_ == State::setup || state_ == State::ringing) {  // later they belong to the 2xx
    repeat_.stop();
    give_up_.stop();
  }
  leg.acknowledged = true;
  if (request.body().empty()) {
    context_.agent.respond(request, 200, "OK");
  } else {
    on_offer(request, leg);
  }
  alert_if_ready();
}

// The user is alerted once both sides have their resources (TS 24.229, 5.1.4.1; RFC 3312, 6).
// Without reliable responses the answer, and with it the QoS flow, only comes after that.
void Call::alert_if_ready() {
  if (caller_ || state_ != State::setup) return;
  const Leg& leg = *active_;
  if (reliable_ && (!leg.acknowledged || !local_ready_)) return;
  if (leg.preconditions && !leg.remote_ready) return;
  state_ = State::ringing;
  SipMessage ringing = invite_response(180, "Ringing");
  if (always_reliable_) {  // RFC 3262, 3
    send_reliably(std::move(ringing));
  } else {
    context_.agent.transactions().respond(*invite_, ringing);
  }
  context_.events.emit("ringing", {{"call", id_}});
  if (config().answer) {
    pick_up_.start(config().answer_delay, [this] { static_cast<void>(answer()); });
  }
}

Result<void> Call::answer() {
  if (caller_ || state_ != State::ringing) return not_now("answered");
  pick_up_.stop();
  SipMessage response = invite_response(200, "OK");
  if (!reliable_) {
    const Direction direction = common(reversed(active_->remote->audio.direction), direction_);
    response.set_body("application/sdp", to_string(describe(*active_, direction)));
  }
  state_ = State::accepted;
  context_.agent.transactions().respond(*invite_, response);
  repeat_until_confirmed(&Call::no_ack);
  return {};
}

Result<void> Call::reject(int status) {
  if (caller_ || (state_ != State::setup && state_ != State::ringing)) return not_now("rejected");
  const std::string_view reason = reason_phrase(status);
  refuse(*invite_, status, reason, false);
  end("local", status, std::string(reason));
  return {};
}

void Call::on_cancel(const SipMessage& request) {
  SipMessage response = SipMessage::response_to(request, 200, "OK");
  if (tag_of(response.header_or("To", "")).empty()) {  // the one of the INVITE (RFC 3261, 9.2)
    response.set("To", fmt::format("{};tag={}", response.header_or("To", ""),
                                   legs_.front().dialog.local_tag));
  }
  context_.agent.transactions().respond(request, response);
  if (state_ != State::setup && state_ != State::ringing) return;
  refuse(*invite_, 487, "Request Terminated", false);
  end("remote", 487, request.header_or("Reason", "cancelled"));
}

// RFC 3261, 13.2.2.4: the number is the one of the INVITE. A smaller one repeats an earlier ACK.
void Call::on_ack(const SipMessage& request) {
  const uint32_t number = request.cseq().value_or(CSeq{}).number;
  const uint32_t expected = invite_ ? invite_->cseq().value_or(CSeq{}).number : 0;
  const bool accepted = state_ != State::setup && state_ != State::ringing;
  if (number > expected || !accepted) {
    context_.events.emit("ack_unmatched", {{"call", id_}, {"cseq", number}, {"invite", expected}});
  }
  if (number != expected || !accepted) return;
  repeat_.stop();
  give_up_.stop();
  if (state_ == State::accepted) establish();
}

// Repeats the last response to the INVITE until PRACK or ACK arrives; this is not the transaction's
// task (RFC 3262, 3; RFC 3261, 13.3.1.4).
void Call::repeat_until_confirmed(void (Call::*on_timeout)()) {
  repeat_interval_ = config().timers.t1;
  repeat_.start(repeat_interval_, [this] { repeat_response(); });
  give_up_.start(config().timers.timeout(), [this, on_timeout] { (this->*on_timeout)(); });
}

void Call::repeat_response() {
  context_.agent.transactions().repeat_response(*invite_);
  repeat_interval_ *= 2;
  // Only the 2xx has an upper limit for the interval.
  if (state_ != State::setup && state_ != State::ringing) {
    repeat_interval_ = std::min(repeat_interval_, config().timers.t2);
  }
  repeat_.start(repeat_interval_, [this] { repeat_response(); });
}

void Call::no_prack() {
  repeat_.stop();
  refuse(*invite_, 500, "Server Internal Error", false);
  end("timeout", 500, "no PRACK");
}

void Call::no_ack() {
  repeat_.stop();
  send_bye(4, "SIP timeout - no ACK");
}

// ---------------------------------------------------------------------------------------------
// Both sides

bool Call::owns(const SipMessage& request) const {
  if (request.method() == "CANCEL") {
    return !caller_ && invite_ &&
           request.header_or("Call-ID", "") == invite_->header_or("Call-ID", "") &&
           tag_of(request.header_or("From", "")) == legs_.front().dialog.remote_tag &&
           request.cseq().value_or(CSeq{}).number == invite_->cseq().value_or(CSeq{}).number;
  }
  return std::ranges::any_of(legs_, [&](const Leg& leg) { return leg.dialog.matches(request); });
}

void Call::on_request(const SipMessage& request) {
  const std::string& method = request.method();
  if (method == "CANCEL") return on_cancel(request);
  if (method == "ACK") return on_ack(request);
  const auto it =
      std::ranges::find_if(legs_, [&](const Leg& leg) { return leg.dialog.matches(request); });
  if (it == legs_.end()) return;
  Leg& leg = *it;
  const uint32_t cseq = request.cseq().value_or(CSeq{}).number;
  if (cseq < leg.dialog.remote_cseq) {  // RFC 3261, 12.2.2
    return context_.agent.respond(request, 500, "Server Internal Error");
  }
  leg.dialog.remote_cseq = cseq;
  if (method == "BYE") {
    on_bye(request, leg);
  } else if (method == "PRACK") {
    on_prack(request, leg);
  } else if (method == "UPDATE" || method == "INVITE") {
    on_offer(request, leg);
  } else {
    context_.agent.respond(request, 200, "OK");
  }
}

void Call::on_bye(const SipMessage& request, const Leg& leg) {
  context_.agent.respond(request, 200, "OK");
  if (active_ != nullptr && &leg != active_) return;  // one of several early dialogs
  if (!caller_ && (state_ == State::setup || state_ == State::ringing)) {
    refuse(*invite_, 487, "Request Terminated", false);  // RFC 3261, 15.1.2
  }
  end("remote", 0, request.header_or("Reason", ""));
}

void Call::on_offer(const SipMessage& request, Leg& leg) {
  const bool invite = request.method() == "INVITE";
  leg.dialog.refresh_target(request);
  if (request.body().empty() && !invite) return context_.agent.respond(request, 200, "OK");
  // An offer of ours has no answer yet, or our answer no confirmation (RFC 3311, 5.2; RFC 3261,
  // 14.2). A reliable 180 carries no answer.
  const bool open = offering_ || !leg.remote || (repeat_.running() && state_ != State::ringing);
  if (open || (invite && state_ != State::established)) {
    return context_.agent.respond(request, 491, "Request Pending");
  }
  const Result<SessionDescription> offer = parse_sdp(request.body());
  if (!offer || !agree(offer.value(), leg)) {
    return refuse(request, 488, reason_phrase(488), true);
  }

  // The answer uses preconditions if both the call and this request do (TS 24.229, 5.1.4A.2).
  const bool preconditions = leg.preconditions && offer.value().audio.preconditions &&
                             (request.lists_token("Require", "precondition") ||
                              request.lists_token("Supported", "precondition"));
  SessionDescription answer =
      describe(leg, common(reversed(offer.value().audio.direction), direction_));
  if (!preconditions) answer.audio.preconditions.reset();
  SipMessage response = SipMessage::response_to(request, 200, "OK");
  for (const std::string& route : request.headers("Record-Route")) {
    response.add("Record-Route", route);
  }
  add_contact(response);
  if (preconditions) response.add("Require", "precondition");
  response.set_body("application/sdp", to_string(answer));
  context_.agent.transactions().respond(request, response);
  if (invite) {
    invite_ = request;
    repeat_until_confirmed(&Call::no_ack);
  }
  if (state_ == State::established) {
    start_media(true);
    context_.events.emit("modified",
                         {{"call", id_},
                          {"by", "remote"},
                          {"direction", std::string(to_string(answer.audio.direction))}});
  }
  alert_if_ready();
}

Result<void> Call::change_direction(Direction direction) {
  if (state_ != State::established || offering_ || repeat_.running()) return not_now("changed");
  requested_direction_ = direction;
  send_reoffer("INVITE", *active_, direction);
  return {};
}

void Call::send_reoffer(std::string_view method, Leg& leg, Direction direction) {
  const bool invite = method == "INVITE";
  SipMessage request = context_.agent.request(method, leg.dialog);
  add_contact(request);
  request.add("Allow", kAllowedMethods);
  if (invite) {
    request.add("Supported", leg.preconditions ? "100rel, precondition" : "100rel");
  } else if (leg.preconditions) {
    request.add("Require", "precondition");  // TS 24.229, 5.1.3.1 a)
  }
  request.set_body("application/sdp", to_string(describe(leg, direction)));
  offering_ = true;
  context_.agent.send(std::move(request),
                      [self = weak_from_this(), &leg, invite,
                       cseq = leg.dialog.local_cseq](const SipMessage* response) {
                        if (const auto call = self.lock()) {
                          call->on_reoffer_response(response, leg, invite, cseq);
                        }
                      });
}

void Call::on_reoffer_response(const SipMessage* response, Leg& leg, bool invite, uint32_t cseq) {
  if (state_ == State::ended) return;
  const int status = response != nullptr ? response->status() : 0;
  if (response != nullptr && status < 200) {
    const auto rseq = parse_number<uint32_t>(response->header_or("RSeq", ""));
    if (invite && rseq && response->lists_token("Require", "100rel")) {
      send_prack(leg, *rseq, cseq, false);
    }
    return;
  }
  const bool accepted = response != nullptr && status < 300;
  if (accepted && invite) context_.agent.send_ack(context_.agent.ack(leg.dialog, cseq));
  if (!std::exchange(offering_, false)) return;  // a repeated 2xx
  const std::optional<Direction> requested = std::exchange(requested_direction_, std::nullopt);

  if (accepted) {
    leg.dialog.refresh_target(*response);
    const Result<SessionDescription> answer = parse_sdp(response->body());
    if (answer && agree(answer.value(), leg)) {
      if (requested) direction_ = *requested;
      if (state_ != State::established) return;
      start_media(true);
      if (requested) {
        context_.events.emit(
            "modified",
            {{"call", id_}, {"by", "local"}, {"direction", std::string(to_string(direction_))}});
      }
      return;
    }
  }
  context_.events.emit("modify_failed", {{"call", id_}, {"status", status}});
  // These end the dialog (RFC 3261, 14.1).
  const bool lost = response == nullptr || status == 408 || status == 481;
  if (lost && state_ == State::established) send_bye(5, "SIP response time-out");
}

void Call::reserve_resources() {
  if (local_ready_ || !config().reserve || reservation_.running()) return;
  reservation_.start(config().reserve_delay, [this] { resources_ready(); });
}

Result<void> Call::report_resources() {
  if (local_ready_ || state_ == State::closing || state_ == State::ended) {
    return not_now("given resources");
  }
  resources_ready();
  return {};
}

void Call::resources_ready() {
  local_ready_ = true;
  reservation_.stop();
  context_.events.emit("resources", {{"call", id_}});
  if (!caller_) return alert_if_ready();
  for (Leg& leg : legs_) confirm_resources(leg);
}

void Call::start_media(bool send) {
  const AudioMedia& remote = active_->remote->audio;
  media_->start({.address = active_->remote->address,
                 .rtp_port = remote.port,
                 .rtcp_port = remote.rtcp_port,
                 .codec = active_->codec,
                 .event_type = active_->agreed.size() > 1
                                   ? std::optional(active_->agreed.back().number)
                                   : std::nullopt,
                 .send = send && sends(common(direction_, reversed(remote.direction)))});
}

void Call::establish() {
  state_ = State::established;
  start_media(true);
  context_.events.emit("established", {{"call", id_},
                                       {"codec", std::string(active_->codec.profile->name)},
                                       {"bitrate", active_->codec.profile->bitrate},
                                       {"remote_address", active_->remote->address},
                                       {"remote_port", active_->remote->audio.port},
                                       {"local_port", media_->port()}});
}

Result<void> Call::hang_up() {
  switch (state_) {
    case State::setup:
    case State::ringing:
      if (!caller_) return reject(486);
      if (cancelled_) return not_now("cancelled");
      cancelled_ = true;
      // Before the first response there is nothing to cancel (RFC 3261, 9.1).
      if (provisional_) {
        context_.agent.transactions().cancel(invite_branch_, "RELEASE_CAUSE;cause=1");
      }
      return {};
    case State::established:
      send_bye(1, "User ends call");
      return {};
    case State::accepted:
    case State::closing:
    case State::ended:
      break;
  }
  return not_now("ended");
}

// Causes of TS 24.229, Table 7.2A.18.11-2.
void Call::send_bye(int cause, std::string_view text) {
  state_ = State::closing;
  repeat_.stop();
  give_up_.stop();
  if (active_->remote) start_media(false);
  SipMessage bye = context_.agent.request("BYE", active_->dialog);
  const std::string reason = fmt::format(R"(RELEASE_CAUSE;cause={};text="{}")", cause, text);
  bye.add("Reason", reason);
  context_.agent.send(std::move(bye),
                      [self = weak_from_this(), reason](const SipMessage* response) {
                        const auto call = self.lock();
                        if (!call || (response != nullptr && response->status() < 200)) return;
                        call->end("local", response != nullptr ? response->status() : 0, reason);
                      });
}

Result<void> Call::report_media() const {
  if (!media_) return Error{Errc::invalid_state, "the call has no media"};
  const MediaReport report = media_->report();
  context_.events.emit("media", {{"call", id_},
                                 {"sent", report.sent},
                                 {"received", report.received},
                                 {"lost", report.lost},
                                 {"reordered", report.reordered},
                                 {"duplicates", report.duplicates},
                                 {"wrong_type", report.wrong_type},
                                 {"jitter_ms", report.jitter_ms},
                                 {"max_gap_ms", report.max_gap_ms},
                                 {"silence_ms", report.silence_ms},
                                 {"delay_samples", report.delay_samples},
                                 {"delay_min_ms", report.delay_min_ms},
                                 {"delay_mean_ms", report.delay_mean_ms},
                                 {"delay_max_ms", report.delay_max_ms},
                                 {"rtcp_sent", report.rtcp_sent},
                                 {"rtcp_received", report.rtcp_received}});
  return {};
}

void Call::abandon() { end("registration", 0, "registration lost"); }

void Call::end(std::string_view by, int status, const std::string& reason) {
  if (state_ == State::ended) return;
  const bool had_media = state_ == State::established || state_ == State::closing;
  state_ = State::ended;
  repeat_.stop();
  give_up_.stop();
  reservation_.stop();
  pick_up_.stop();
  if (had_media) static_cast<void>(report_media());
  media_.reset();
  context_.events.emit(
      "ended", {{"call", id_}, {"by", std::string(by)}, {"status", status}, {"reason", reason}});
}

}  // namespace gstack::ims_client
