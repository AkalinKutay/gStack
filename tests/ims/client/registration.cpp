#include "tests/ims/client/registration.h"

#include <fmt/format.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <utility>
#include <variant>

#include "tests/ims/client/text.h"

namespace gstack::ims_client {
namespace {

using std::chrono::seconds;

constexpr size_t kMaxDatagram = 1300;        // RFC 3261, 18.1.1
constexpr uint32_t kExtraSaLifetime_s = 30;  // TS 24.229, 5.1.1.5.1
constexpr unsigned kMaxChallenges = 5;       // no standard value; ends a loop of 401 responses
constexpr uint32_t kFirstTenDigitSpi = 1000000000;  // "spivalue = 10DIGIT", TS 33.203, Annex H
constexpr uint16_t kDefaultPort = 5060;             // RFC 3261, 19.1.2
constexpr uint16_t kFirstProtectedPort = 20000;     // below the ports that the kernel hands out
constexpr uint16_t kProtectedPorts = 9000;

std::string_view name_of(Integrity integrity) noexcept {
  return integrity == Integrity::hmac_sha1_96 ? "hmac-sha-1-96" : "hmac-md5-96";
}

std::string_view name_of(Encryption encryption) noexcept {
  switch (encryption) {
    case Encryption::null:
      return "null";
    case Encryption::aes_cbc:
      return "aes-cbc";
    case Encryption::des_ede3_cbc:
      return "des-ede3-cbc";
  }
  return {};
}

// TS 23.003 V17.11.0, 13.8: "urn:gsma:imei:90420156-025763-0"
std::string instance_id(std::string_view imei) {
  return fmt::format("urn:gsma:imei:{}-{}-0", imei.substr(0, 8), imei.substr(8, 6));
}

// A failed re-registration for which the UE starts over (TS 24.229, 5.1.1.4.1; NG.114, 2.2.1.6).
bool calls_for_initial(int status) noexcept {
  constexpr std::array kStatuses{403, 408, 500, 503, 504};
  return std::ranges::find(kStatuses, status) != kStatuses.end();
}

}  // namespace

Registration::Registration(const ClientConfig& config, TimerQueue& timers, SipTransport& transport,
                           SaDatabase& sas, Transactions& transactions, const EventLog& events,
                           const Deviations& deviations, Hooks hooks)
    : config_(config),
      transport_(transport),
      sas_(sas),
      transactions_(transactions),
      events_(events),
      deviations_(deviations),
      hooks_(std::move(hooks)),
      sim_(config.k, config.opc, config.sqn),
      contact_user_(random_token()),
      renewal_(timers),
      lifetime_(timers),
      retired_end_(timers),
      retired_poll_(timers) {}

Registration::~Registration() {
  for (auto* security : {&pending_, &retired_, &active_}) release(*security);
}

std::string Registration::contact_uri(uint16_t port) const {
  return fmt::format("sip:{}@{}:{}", contact_user_, config_.address, port);
}

Protocol Registration::protocol_for(const SipMessage& message) const {
  if (config_.transport != TransportChoice::automatic) {
    return config_.transport == TransportChoice::tcp ? Protocol::tcp : Protocol::udp;
  }
  constexpr size_t kViaSize = 80;  // the header that the transaction adds
  return message.to_string().size() + kViaSize > kMaxDatagram ? Protocol::tcp : Protocol::udp;
}

Outbound Registration::outbound() const {
  Outbound out;
  uint16_t server = config_.pcscf_port;
  if (active_) {
    server = active_->sa.pcscf.port_s;
    out.flow = {.local_port = active_->sa.ue.port_c, .remote_port = server};
    out.sent_by = active_->sa.ue.port_s;
    out.security_verify = active_->verify;
  } else {
    out.flow = {.local_port = config_.port, .remote_port = server};
    out.sent_by = config_.port;
  }
  out.contact = contact_uri(out.sent_by);
  out.public_id = public_ids_.empty() ? config_.impu : public_ids_.front();
  out.route.push_back(fmt::format("<sip:{}:{};lr>", config_.pcscf, server));
  out.route.insert(out.route.end(), service_route_.begin(), service_route_.end());
  return out;
}

Result<void> Registration::start(const Order& order) {
  if (attempt_) return Error{Errc::invalid_state, "a registration is in progress"};
  if (order.remove && !registered_) return Error{Errc::invalid_state, "not registered"};
  Attempt attempt;
  attempt.order = order;
  attempt.expires_s = order.remove ? 0 : order.expires_s.value_or(config_.expires_s);
  attempt.initial = !registered_ || order.unprotected;
  begin(attempt);

  if (order.reuse_nonce.value_or(!attempt.initial) && credentials_) {
    if (order.nonce_count.value_or(config_.nonce_count) == NonceCount::increment) {
      ++credentials_->nonce_count;
    }
    attempt.authorization = answer_authorization(*credentials_);
  } else {
    attempt.authorization = first_authorization(config_.impi, config_.domain);
  }
  attempt_ = std::move(attempt);
  send_register();
  return {};
}

// A new series of REGISTER requests, with its own Call-ID.
void Registration::begin(Attempt& attempt) {
  attempt.call_id = fmt::format("{}@{}", random_token(), config_.address);
  attempt.from_tag = random_token();
  attempt.cseq = 0;
  renew_security_client(attempt);
}

// Also used after an invalid challenge, which is answered on the old path with new parameters
// (TS 24.229, 5.1.1.5.3).
void Registration::renew_security_client(Attempt& attempt) {
  attempt.over_sas = active_ && !attempt.order.unprotected;
  if (attempt.over_sas) {
    attempt.flow = {.local_port = active_->sa.ue.port_c, .remote_port = active_->sa.pcscf.port_s};
    attempt.sent_by = active_->sa.ue.port_s;
    attempt.verify = active_->verify;
  } else {
    attempt.flow = {.local_port = config_.port, .remote_port = config_.pcscf_port};
    attempt.sent_by = config_.port;
    attempt.verify.clear();
  }
  attempt.ue.spi_c = kFirstTenDigitSpi + random_u32() % (UINT32_MAX - kFirstTenDigitSpi);
  attempt.ue.spi_s = attempt.ue.spi_c + 1;
  attempt.ue.port_c = unused_port();
  do {
    attempt.ue.port_s = server_port_ != 0 ? server_port_ : unused_port();
  } while (attempt.ue.port_s == attempt.ue.port_c);
}

void Registration::send_register() {
  Attempt& a = *attempt_;
  const bool agreement = config_.security == SecurityMode::ipsec;
  SipMessage request = SipMessage::request("REGISTER", "sip:" + config_.domain);
  request.add("Max-Forwards", "70");
  request.add("From", fmt::format("<{}>;tag={}", config_.impu, a.from_tag));
  request.add("To", fmt::format("<{}>", config_.impu));
  request.add("Call-ID", a.call_id);
  request.add("CSeq", fmt::format("{} REGISTER", ++a.cseq));
  request.add("Contact",
              fmt::format(R"(<{}>;+sip.instance="<{}>";)"
                          R"(+g.3gpp.icsi-ref="urn%3Aurn-7%3A3gpp-service.ims.icsi.mmtel";)"
                          "audio;expires={}",
                          contact_uri(a.sent_by), instance_id(config_.imei), a.expires_s));
  request.add("Expires", fmt::format("{}", a.expires_s));
  request.add("Supported", config_.security == SecurityMode::none ? "path" : "path, sec-agree");
  if (agreement) {
    request.add("Require", "sec-agree");
    request.add("Proxy-Require", "sec-agree");
    request.add("Security-Client",
                security_client(config_.offers, a.ue, config_.announce_protocol));
    if (!a.verify.empty()) request.add("Security-Verify", a.verify);
  }
  request.add("Authorization", a.authorization);
  if (!a.verify.empty() && !config_.access_network.empty()) {  // only over an SA (5.1.1.2.1 h)
    request.add("P-Access-Network-Info", config_.access_network);
  }
  a.flow.protocol = protocol_for(request);
  transactions_.send(std::move(request), a.flow, a.sent_by,
                     [this, call_id = a.call_id](const SipMessage* response) {
                       // A response to an attempt that was given up means nothing to the next one.
                       if (attempt_ && attempt_->call_id == call_id) on_response(response);
                     });
}

void Registration::on_response(const SipMessage* response) {
  if (response == nullptr) return fail(0, "no response");
  const int status = response->status();
  if (status < 200) return;
  if (status < 300) return on_success(*response);
  if (status == 401) return on_challenge(*response);
  if (status == 423 && !attempt_->shortened) {
    const auto min = parse_number<uint32_t>(response->header_or("Min-Expires", ""));
    if (min && *min > attempt_->expires_s) {
      attempt_->shortened = true;
      attempt_->expires_s = *min;
      return send_register();
    }
  }
  if (status == 421 || status == 494) {
    events_.emit("security_required", {{"require", response->headers("Require")},
                                       {"security_server", response->headers("Security-Server")}});
  }
  fail(status, response->reason());
}

void Registration::on_challenge(const SipMessage& response) {
  Attempt& a = *attempt_;
  if (a.order.fault == Fault::ignore_challenge) {
    events_.emit("challenge_ignored", {{"security_server", response.headers("Security-Server")}});
    release(pending_);
    attempt_.reset();
    return;
  }
  if (++a.challenges > kMaxChallenges) return fail(401, "too many challenges");
  const Result<Challenge> challenge = select_challenge(response.headers("WWW-Authenticate"));
  if (!challenge) return fail(401, challenge.error().message);

  Usim::Outcome outcome = Usim::MacFailure{};
  if (std::exchange(a.order.fault,
                    a.order.fault == Fault::mac_failure ? Fault::none : a.order.fault) !=
      Fault::mac_failure) {
    outcome = sim_.authenticate(challenge.value().rand, challenge.value().autn);
  }
  if (const auto* keys = std::get_if<Usim::Success>(&outcome)) {
    events_.emit("challenge", {{"result", "valid"}, {"amf", to_hex(keys->amf)}});
    return answer(challenge.value(), *keys, response);
  }

  // No SAs come from an invalid challenge (TS 24.229, 5.1.1.5.3), and only two are answered
  // (5.1.1.5.12).
  release(pending_);
  const auto* sync = std::get_if<Usim::SyncFailure>(&outcome);
  events_.emit("challenge", {{"result", sync != nullptr ? "sync_failure" : "mac_failure"}});
  if (++a.invalid_challenges > 2) return fail(401, "third invalid challenge");
  const Credentials credentials{.username = config_.impi,
                                .realm = challenge.value().realm,
                                .uri = "sip:" + config_.domain,
                                .nonce = challenge.value().nonce,
                                .algorithm = challenge.value().algorithm,
                                .opaque = challenge.value().opaque,
                                .password = {},
                                .cnonce = random_token(),
                                .nonce_count = 1,
                                .qop_auth = challenge.value().qop_auth};
  a.authorization = sync != nullptr
                        ? sync_failure_authorization(credentials, sync->auts, config_.auts_form)
                        : mac_failure_authorization(credentials);
  renew_security_client(a);
  send_register();
}

void Registration::answer(const Challenge& challenge, const Usim::Success& keys,
                          const SipMessage& response) {
  Attempt& a = *attempt_;
  if (config_.security == SecurityMode::ipsec) {
    const Result<SecurityAgreement> agreement =
        agree_security(response.headers("Security-Server"), config_.offers, a.ue);
    if (!agreement) {
      // Start again with a new Call-ID (TS 24.229, 5.1.1.5.1), once.
      if (std::exchange(a.restarted, true)) return fail(401, agreement.error().message);
      events_.emit("security_refused", {{"reason", agreement.error().message}});
      begin(a);
      a.authorization = first_authorization(config_.impi, config_.domain);
      return send_register();
    }
    const uint16_t server_port = agreement.value().sa.pcscf.port_s;
    if (a.over_sas && server_port != active_->sa.pcscf.port_s &&
        !deviations_.tolerates(
            Deviation::server_port_change,
            fmt::format("port_ps {} becomes {}", active_->sa.pcscf.port_s, server_port))) {
      // The proposal is not acceptable (TS 33.203, 7.3.2.2); without SAs any port is.
      const bool again = config_.renew && !a.order.remove;
      fail(401, "the renewal changes port_ps");
      if (again) static_cast<void>(start({.unprotected = true}));
      return;
    }
    if (const Result<void> secured = secure(agreement.value(), keys); !secured) {
      return fail(401, secured.error().message);
    }
  }

  Credentials credentials{.username = config_.impi,
                          .realm = challenge.realm,
                          .uri = "sip:" + config_.domain,
                          .nonce = challenge.nonce,
                          .algorithm = challenge.algorithm,
                          .opaque = challenge.opaque,
                          .password = std::string(keys.res.begin(), keys.res.end()),
                          .cnonce = random_token(),
                          .nonce_count = 1,
                          .qop_auth = challenge.qop_auth};
  if (a.order.fault == Fault::wrong_response) credentials.password.front() ^= 1;
  a.authorization = answer_authorization(credentials);
  a.credentials = std::move(credentials);
  send_register();
}

// Sets up the temporary SAs; the next REGISTER goes over them.
Result<void> Registration::secure(const SecurityAgreement& agreement, const Usim::Success& keys) {
  release(pending_);
  Attempt& a = *attempt_;
  const SaSet& sa = agreement.sa;
  pending_ = Security{.sa = sa, .verify = agreement.verify};
  if (server_port_ == 0) {
    if (Result<void> opened = open_protected(sa.ue.port_s); !opened) return opened;
    server_port_ = sa.ue.port_s;
  }
  if (Result<void> opened = open_protected(sa.ue.port_c); !opened) return opened;
  Block ik = keys.ik;
  if (a.order.fault == Fault::wrong_ik) ik.front() ^= 1;
  if (Result<void> installed = sas_.install(sa, keys.ck, ik); !installed) return installed;
  a.flow = {.local_port = sa.ue.port_c, .remote_port = sa.pcscf.port_s};
  a.sent_by = sa.ue.port_s;
  a.verify = agreement.verify;
  return {};
}

// RFC 3261, 10.2.4 and 10.3, step 8: the response lists every binding with its time.
std::optional<uint32_t> Registration::granted_expiry(const SipMessage& response,
                                                     const Attempt& attempt) const {
  const std::string ours = contact_uri(attempt.sent_by);
  for (const std::string& value : response.list("Contact")) {
    const Result<NameAddr> contact = parse_name_addr(value);
    if (!contact) continue;
    std::string_view uri = contact.value().uri;
    if (take_until(uri, ';') != ours) continue;
    const std::string* expires = find_param(contact.value().params, "expires");
    return parse_number<uint32_t>(expires != nullptr ? *expires
                                                     : response.header_or("Expires", ""));
  }
  return std::nullopt;
}

void Registration::on_success(const SipMessage& response) {
  const std::optional<uint32_t> granted = granted_expiry(response, *attempt_);
  if (attempt_->order.remove) {
    if (granted.value_or(0) != 0) return fail(response.status(), "the binding is still there");
  } else {
    // Only an authentication or existing SAs let the UE use the IMS (TS 33.203, 7.4.0, 7.4.1a).
    if (config_.security == SecurityMode::ipsec && !attempt_->over_sas && !pending_) {
      return fail(response.status(), "accepted without an authentication");
    }
    if (!granted || (*granted == 0 && attempt_->expires_s != 0)) {
      return fail(response.status(), "our contact is not among the bindings of the response");
    }
  }
  Attempt attempt = std::move(*attempt_);
  attempt_.reset();
  const uint32_t expires = granted.value_or(0);
  if (attempt.order.remove || expires == 0) {
    clear();
    events_.emit("deregistered", {{"by", "ue"}});
    return;
  }

  registered_ = true;
  if (attempt.credentials) credentials_ = std::move(attempt.credentials);
  service_route_ = response.list("Service-Route");
  public_ids_.clear();
  for (const std::string& value : response.list("P-Associated-URI")) {
    if (const Result<NameAddr> id = parse_name_addr(value)) public_ids_.push_back(id.value().uri);
  }
  if (pending_) {
    retire_active();
    active_ = std::exchange(pending_, std::nullopt);
  }
  schedule(expires);

  const SaSet sa = active_ ? active_->sa : SaSet{};
  events_.emit(
      "registered",
      {{"expires", expires},
       {"initial", attempt.initial},
       {"authenticated", attempt.challenges != 0},
       {"public_ids", public_ids_},
       {"service_route", service_route_},
       {"security", active_ ? fmt::format("{}/{}", name_of(sa.integrity), name_of(sa.encryption))
                            : std::string("none")},
       {"spi_uc", sa.ue.spi_c},
       {"spi_us", sa.ue.spi_s},
       {"spi_pc", sa.pcscf.spi_c},
       {"spi_ps", sa.pcscf.spi_s},
       {"port_uc", sa.ue.port_c},
       {"port_us", sa.ue.port_s},
       {"port_pc", sa.pcscf.port_c},
       {"port_ps", sa.pcscf.port_s}});
  if (attempt.initial) hooks_.on_initial();
}

void Registration::schedule(uint32_t expires_s) {
  const seconds lifetime(expires_s + kExtraSaLifetime_s);
  active_until_ = std::max(active_until_, lifetime_.queue().now() + lifetime);  // never shortened
  lifetime_.start(lifetime, [this] {
    attempt_.reset();
    events_.emit("registration_expired");
    clear();
  });
  renewal_.stop();
  if (!config_.renew) return;
  const seconds delay(expires_s > 1200 ? expires_s - 600 : expires_s / 2);  // 5.1.1.4.1
  // Another registration in progress renews as well, or ends in fail().
  renewal_.start(delay, [this] { static_cast<void>(start({})); });
}

void Registration::fail(int status, const std::string& reason) {
  const Attempt attempt = std::move(*attempt_);
  attempt_.reset();
  release(pending_);
  events_.emit("registration_failed",
               {{"status", status}, {"reason", reason}, {"initial", attempt.initial}});
  if (attempt.initial || attempt.order.remove) return;
  // Without any answer the SAs are considered dead, and with them the registration (5.1.1.2.1). A
  // 2xx comes here if it shows that the binding is gone.
  const bool lost = status < 300;
  if (lost) clear();
  if (config_.renew && (lost || calls_for_initial(status))) {
    static_cast<void>(start({.unprotected = true}));
  }
}

void Registration::end_by_network(bool register_again) {
  if (!registered_) return;
  attempt_.reset();
  events_.emit("deregistered", {{"by", "network"}});
  clear();
  if (register_again) static_cast<void>(start({}));
}

const Registration::Security* Registration::find(const Flow& flow) const {
  for (const auto* security : {&active_, &pending_, &retired_}) {
    if (!security->has_value()) continue;
    const SaSet& sa = (*security)->sa;
    const std::pair ports{flow.local_port, flow.remote_port};
    if (ports == std::pair{sa.ue.port_s, sa.pcscf.port_c} ||
        ports == std::pair{sa.ue.port_c, sa.pcscf.port_s}) {
      return &**security;
    }
  }
  return nullptr;
}

// A 401 may come over either set in a renewal: TS 33.203, 7.4.1a names the old one, TS 24.229,
// 5.2.2.2 the one of the request. Over TCP every answer comes on the connection of the request
// (5.2.2.2, NOTE 3).
const char* Registration::refusal_of_register_answer(int status, const Flow& flow,
                                                     const Flow& sent) const {
  const Security* security = find(flow);
  const bool renews = is_pending(find(sent)) && attempt_ && attempt_->over_sas;
  if (security != find(sent)) {
    const bool old_one = renews && active_ && security == &*active_;
    return old_one && status >= 300 ? nullptr : "wrong security association for REGISTER";
  }
  if (!renews || status < 300 || status == 401 || flow.protocol == Protocol::tcp) return nullptr;
  return deviations_.tolerates(Deviation::failure_on_new_sa, fmt::format("status {}", status))
             ? nullptr
             : "refused renewal over the new security associations";
}

const char* Registration::refusal(const SipMessage& message, const Flow& flow) const {
  const Flow* sent = message.is_request() ? nullptr : transactions_.flow_of(message);
  if (flow.local_port == config_.port) {
    if (!message.is_request()) {
      const bool allowed = sent == nullptr || sent->local_port == config_.port;
      return allowed ? nullptr : "unprotected response to a protected request";
    }
    // TS 33.203, 7.1, rule 4 for the UE.
    if (config_.security == SecurityMode::ipsec) return "unprotected request";
    return registered_ ? nullptr : "request without registration";
  }
  const Security* security = find(flow);
  if (security == nullptr) return "no security association between these ports";
  if (flow.protocol == Protocol::udp && flow.local_port != security->sa.ue.port_s) {
    return "UDP message on the protected client port";  // TS 33.203, 7.1
  }
  if (!message.is_request() && message.cseq().value_or(CSeq{}).method == "REGISTER") {
    return sent != nullptr ? refusal_of_register_answer(message.status(), flow, *sent) : nullptr;
  }
  if (is_pending(security) &&
      !deviations_.tolerates(Deviation::traffic_on_new_sa, message.first_line())) {
    return "new security associations before the end of the registration";
  }
  return nullptr;
}

void Registration::on_accepted_message(const Flow& flow) {
  if (!retired_ || !active_ || find(flow) != &*active_) return;
  active_used_ = true;
  drop_retired();
}

void Registration::retire_active() {
  if (active_) old_pcscf_ports_.insert(active_->sa.pcscf.port_s);
  release(retired_);
  retired_ = std::exchange(active_, std::nullopt);
  active_used_ = false;
  retired_poll_.stop();
  retired_end_.start(
      std::max(TimerQueue::Clock::duration{}, active_until_ - retired_end_.queue().now()),
      [this] { release(retired_); });
}

// TS 24.229, 5.1.1.5.1: the old SAs go once the new ones are used and no transaction needs them.
void Registration::drop_retired() {
  if (!retired_ || !active_used_) return;
  const SaSet& sa = retired_->sa;
  if (transactions_.uses(sa.ue.port_c, sa.pcscf.port_s) ||
      transactions_.uses(sa.ue.port_s, sa.pcscf.port_c)) {
    retired_poll_.start(seconds(1), [this] { drop_retired(); });
    return;
  }
  release(retired_);
}

// The P-CSCF may use a name instead of its address (TS 24.229, 5.2.6.4.3); it cannot be checked
// here.
bool Registration::names_pcscf(std::string_view host) const {
  constexpr std::string_view kAddress = "0123456789.";
  const bool name = !host.starts_with('[') && host.find_first_not_of(kAddress) != host.npos;
  return name || host == config_.pcscf;
}

std::optional<Flow> Registration::response_flow(const Flow& received, const Via& via) const {
  const bool datagram = received.protocol == Protocol::udp;
  const uint16_t port = via.port != 0 ? via.port : kDefaultPort;
  const Security* security = find(received);
  if (security == nullptr) {
    if (!datagram) return received;
    const bool to_source = find_param(via.params, "rport") != nullptr;  // RFC 3581, 4
    return Flow{.local_port = received.local_port,
                .remote_port = to_source ? received.remote_port : port};
  }
  // Only two pairs of ports have an SA. The standard's P-CSCF receives datagrams on port_ps;
  // Kamailio names the port that it sent from, port_pc.
  const SaSet& sa = security->sa;
  const bool right = port == sa.pcscf.port_s && names_pcscf(via.host);
  const bool goes_on =
      right || deviations_.tolerates(Deviation::via_port, fmt::format("{}:{}", via.host, port));
  if (!datagram) return received;  // the connection leads back whatever the Via says
  if (!goes_on) return std::nullopt;
  if (right) return Flow{.local_port = sa.ue.port_c, .remote_port = sa.pcscf.port_s};
  return Flow{.local_port = sa.ue.port_s, .remote_port = sa.pcscf.port_c};
}

std::optional<Flow> Registration::request_flow(const SipMessage& request) const {
  Flow flow = outbound().flow;
  flow.protocol = protocol_for(request);
  const std::vector<std::string> routes = request.list("Route");
  std::string hop = request.uri();
  if (!routes.empty()) {
    const Result<NameAddr> first = parse_name_addr(routes.front());
    hop = first ? first.value().uri : routes.front();
  }
  if (const Result<Uri> uri = parse_uri(hop); uri && names_pcscf(uri.value().host)) {
    // The hop may ask for TCP (RFC 3261, 19.1.1); UDP stays forbidden for a long request.
    const std::string* transport = find_param(uri.value().params, "transport");
    if (config_.transport == TransportChoice::automatic && transport != nullptr &&
        iequals(*transport, "tcp")) {
      flow.protocol = Protocol::tcp;
    }
    const uint16_t port = uri.value().port != 0 ? uri.value().port : kDefaultPort;
    if (port == flow.remote_port) return flow;
    if (!active_) {  // whichever unprotected port the P-CSCF expects it on (5.2.6.3.4)
      flow.remote_port = port;
      return flow;
    }
    if (old_pcscf_ports_.contains(port)) {
      const bool tolerated = deviations_.tolerates(
          Deviation::server_port_change, fmt::format("the dialog still names port_ps {}", port));
      return tolerated ? std::optional(flow) : std::nullopt;
    }
  }
  return deviations_.tolerates(Deviation::route, hop) ? std::optional(flow) : std::nullopt;
}

uint16_t Registration::unused_port() const {
  const auto taken = [this](uint16_t port) {
    for (const auto* security : {&active_, &pending_, &retired_}) {
      if (security->has_value() && (*security)->sa.ue.port_c == port) return true;
    }
    return port == server_port_ || port == config_.port;
  };
  uint16_t port = 0;
  do {
    port = static_cast<uint16_t>(kFirstProtectedPort + random_u32() % kProtectedPorts);
  } while (taken(port));
  return port;
}

// The guard comes first, so that the port never accepts an unprotected message.
Result<void> Registration::open_protected(uint16_t port) {
  if (Result<void> guarded = sas_.guard(port); !guarded) return guarded;
  Result<void> opened = transport_.open(port);
  if (!opened) sas_.unguard(port);
  return opened;
}

void Registration::release(std::optional<Security>& security) {
  if (!security) return;
  const SaSet sa = security->sa;
  security.reset();
  transactions_.abandon(sa.ue.port_c, sa.pcscf.port_s);
  transactions_.abandon(sa.ue.port_s, sa.pcscf.port_c);
  // Connections end while their SA still exists; afterwards the peer would never learn of it.
  transport_.close(sa.ue.port_c);
  transport_.disconnect(sa.ue.port_s, sa.pcscf.port_c);
  if (!active_ && !pending_ && !retired_ && server_port_ != 0) {
    transport_.close(server_port_);
    sas_.unguard(std::exchange(server_port_, uint16_t{0}));
  }
  sas_.remove(sa);
  sas_.unguard(sa.ue.port_c);
}

void Registration::clear() {
  renewal_.stop();
  lifetime_.stop();
  retired_end_.stop();
  retired_poll_.stop();
  active_until_ = {};
  release(pending_);
  release(retired_);
  release(active_);
  old_pcscf_ports_.clear();
  credentials_.reset();
  public_ids_.clear();
  service_route_.clear();
  if (std::exchange(registered_, false)) hooks_.on_lost();
}

}  // namespace gstack::ims_client
