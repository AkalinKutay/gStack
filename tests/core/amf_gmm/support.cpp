#include "tests/core/amf_gmm/support.h"

#include <algorithm>
#include <string_view>
#include <utility>
#include <variant>

namespace gstack::core::amf::test {
namespace {

constexpr std::string_view kSnn = "5G:mnc001.mcc001.3gppnetwork.org";
constexpr size_t kHeader = 7;  // TS 24.501 9.1.1, security protected message
constexpr uint32_t kCountMask = 0xFFFFFF;

// S1 mode; ER-NSSAI is not set (TS 24.501 9.11.3.1).
constexpr std::array<uint8_t, 3> kMmCapability{0x01, 0x00, 0x00};
constexpr std::array<uint8_t, 4> kS1Capability{0xE0, 0xE0, 0x00, 0x00};

bool is_ciphered(SecurityHeader header) {
  return header == SecurityHeader::integrity_ciphered ||
         header == SecurityHeader::integrity_ciphered_new_context;
}

// TS 24.501 4.4.4.2 and core-network.md 2.5
void check_unprotected(BytesView pdu) {
  if ((pdu[1] & 0x0F) != 0) {
    return;
  }
  const nas::Decoded<nas::DownlinkMm> decoded = nas::decode_downlink_mm(pdu);
  GSTACK_ASSERT(decoded);
  const nas::DownlinkMm& message = *decoded.message;
  if (const auto* reject = std::get_if<nas::RegistrationReject>(&message)) {
    GSTACK_ASSERT(reject->cause == nas::MmCause::ue_identity_not_derived ||
                  reject->cause == nas::MmCause::invalid_mandatory_information ||
                  reject->cause == nas::MmCause::conditional_ie_error);
  } else if (const auto* service = std::get_if<nas::ServiceReject>(&message)) {
    GSTACK_ASSERT(service->cause == nas::MmCause::ue_identity_not_derived);
  } else if (const auto* identity = std::get_if<nas::IdentityRequest>(&message)) {
    GSTACK_ASSERT(identity->identity_type == nas::IdentityType::suci);
  } else {
    GSTACK_ASSERT(std::holds_alternative<nas::AuthenticationRequest>(message) ||
                  std::holds_alternative<nas::AuthenticationReject>(message) ||
                  std::holds_alternative<nas::UeDeregistrationAccept>(message));
  }
}

}  // namespace

// ---- NasEnd

Bytes NasEnd::protect(BytesView plain, SecurityHeader header) {
  const uint32_t count = ul_count;
  ul_count = (ul_count + 1) & kCountMask;
  const Bytes body =
      is_ciphered(header) ? crypt(count, false, plain) : Bytes(plain.begin(), plain.end());
  Bytes pdu{0x7E, static_cast<uint8_t>(header), 0, 0, 0, 0, static_cast<uint8_t>(count)};
  pdu.resize(kHeader + body.size());
  std::copy(body.begin(), body.end(), pdu.begin() + kHeader);
  const std::array<uint8_t, 4> code = mac(count, false, BytesView(pdu).subspan(6));
  std::copy(code.begin(), code.end(), pdu.begin() + 2);
  return pdu;
}

std::optional<Bytes> NasEnd::unprotect(BytesView pdu) {
  GSTACK_ASSERT(pdu.size() > kHeader && pdu[0] == 0x7E);
  uint32_t count = (dl_count & ~0xFFU) | pdu[6];
  if (count < dl_count) {
    count += 0x100;
  }
  const std::array<uint8_t, 4> code = mac(count, true, pdu.subspan(6));
  if (!std::equal(code.begin(), code.end(), pdu.begin() + 2)) {
    return std::nullopt;
  }
  dl_count = count + 1;
  const BytesView body = pdu.subspan(kHeader);
  return is_ciphered(static_cast<SecurityHeader>(pdu[1])) ? crypt(count, true, body)
                                                          : Bytes(body.begin(), body.end());
}

// ---- TestUe

Suci null_suci(const Supi& supi, const PlmnId& home) {
  Suci suci{home, "0", 0, 0, {}};
  const std::string msin = supi.imsi.substr(home.mcc.size() + home.mnc.size());
  for (size_t i = 0; i < msin.size(); i += 2) {
    const int high = i + 1 < msin.size() ? msin[i + 1] - '0' : 0xF;
    suci.output.push_back(static_cast<uint8_t>(high << 4 | (msin[i] - '0')));
  }
  return suci;
}

TestUe::TestUe(const fakes::FakeSubscriber& subscriber)
    : supi(subscriber.supi), suci(null_suci(subscriber.supi, kPlmn)), keys(subscriber.keys) {}

nas::SuciIdentity identity_of(const Suci& suci) {
  nas::SuciIdentity identity;
  identity.home = *nas::Plmn::from(suci.home);
  identity.routing_indicator = *nas::Text<4>::from(suci.routing_indicator);
  identity.scheme = suci.scheme;
  identity.key_id = suci.key_id;
  identity.output = BytesView(suci.output);
  return identity;
}

nas::RegistrationRequest TestUe::request(nas::RegistrationKind kind) const {
  nas::RegistrationRequest m;
  m.registration_type = {kind, true};
  m.ngksi = {ngksi, false};
  if (guti) {
    m.mobile_identity = *guti;
  } else {
    m.mobile_identity = identity_of(suci);
  }
  if (kind != nas::RegistrationKind::periodic_updating) {
    m.mm_capability = BytesView(kMmCapability);
    m.ue_security_capability = capability;
    m.s1_ue_network_capability = BytesView(kS1Capability);
    m.requested_nssai.emplace().push_back({SNssai{}, {}});
    m.requested_drx = nas::DrxCycle::t64;
    m.usage_setting = nas::UsageSetting::voice_centric;
  }
  return m;
}

Bytes TestUe::initial(const nas::RegistrationRequest& message) {
  last_request_ = encode(message);
  nas::RegistrationRequest outer;
  outer.registration_type = message.registration_type;
  outer.ngksi = message.ngksi;
  outer.mobile_identity = message.mobile_identity;
  outer.ue_security_capability = message.ue_security_capability;
  outer.additional_guti = message.additional_guti;
  outer.ue_status = message.ue_status;
  request_was_plain_ = !security.has_value();
  if (!security) {
    return encode(outer);
  }
  Bytes container;
  if (encode(outer) != last_request_) {
    container = security->cipher(last_request_);
    outer.nas_message_container = BytesView(container);
  }
  return security->protect(encode(outer), SecurityHeader::integrity);
}

nas::UeDeregistrationRequest TestUe::deregistration(bool switch_off) const {
  nas::UeDeregistrationRequest request;
  request.deregistration_type.switch_off = switch_off;
  request.ngksi = {ngksi, false};
  if (guti) {
    request.mobile_identity = *guti;
  } else {
    request.mobile_identity = identity_of(suci);
  }
  return request;
}

nas::ServiceRequest TestUe::service_request() const {
  nas::ServiceRequest request;
  request.ngksi = {ngksi, false};
  request.s_tmsi = guti->s_tmsi;
  return request;
}

// 4.4.4.1, 4.4.5: ciphered as soon as the secure exchange is established
Bytes TestUe::send(const Bytes& message) {
  if (!security) {
    return message;
  }
  return security->protect(message,
                           secure ? SecurityHeader::integrity_ciphered : SecurityHeader::integrity);
}

std::optional<Bytes> TestUe::receive(BytesView pdu) {
  const auto header = static_cast<SecurityHeader>(pdu[1] & 0x0F);
  Bytes message;
  if (header == SecurityHeader::plain) {
    if (secure) {
      return std::nullopt;
    }
    message.assign(pdu.begin(), pdu.end());
  } else if (header == SecurityHeader::integrity_new_context) {
    message.assign(pdu.begin() + kHeader, pdu.end());
  } else {
    if (!security) {
      return std::nullopt;
    }
    std::optional<Bytes> opened = security->unprotect(pdu);
    if (!opened) {
      return std::nullopt;
    }
    message = *std::move(opened);
    secure = true;
  }
  const nas::Decoded<nas::DownlinkMm> decoded = nas::decode_downlink_mm(message);
  GSTACK_ASSERT(decoded && "the AMF sent something that has no coding");
  received.push_back(static_cast<nas::MmType>(message[2]));
  plain.push_back(message);
  was_protected.push_back(header != SecurityHeader::plain);
  const nas::DownlinkMm& m = *decoded.message;
  if (const auto* reject = std::get_if<nas::RegistrationReject>(&m)) {
    reject_cause = reject->cause;
  }
  if (std::holds_alternative<nas::AuthenticationReject>(m) ||
      reject_cause == nas::MmCause::ue_identity_not_derived ||
      reject_cause == nas::MmCause::illegal_ue) {
    guti.reset();
    security.reset();
    ngksi = nas::KeySetId::kNone;
  }
  if (!answers) {
    return std::nullopt;
  }
  if (std::holds_alternative<nas::IdentityRequest>(m)) {
    return send(encode(nas::IdentityResponse{identity_of(suci)}));
  }
  if (const auto* request = std::get_if<nas::AuthenticationRequest>(&m)) {
    return authenticate(*request);
  }
  if (std::holds_alternative<nas::SecurityModeCommand>(m)) {
    return take_security(pdu);
  }
  if (const auto* accept = std::get_if<nas::RegistrationAccept>(&m)) {
    if (accept->guti) {
      guti = accept->guti;
      return send(encode(nas::RegistrationComplete{}));
    }
  }
  return std::nullopt;
}

// 5.4.1.3.3, 5.4.1.3.6; TS 33.501 6.1.3.2.0, step 7
std::optional<Bytes> TestUe::authenticate(const nas::AuthenticationRequest& request) {
  nas::AuthenticationFailure failure;
  const auto refuse = [&](nas::MmCause cause) {
    failure.cause = cause;
    return send(encode(failure));
  };
  const std::unique_ptr<AkaAlgorithm> aka = make_aka(keys).value();
  if (refuse_challenge && *refuse_challenge != nas::MmCause::synch_failure) {
    return refuse(*refuse_challenge);
  }
  if (request.ngksi.value == ngksi) {
    return refuse(nas::MmCause::ngksi_already_in_use);
  }
  const std::array<uint8_t, 16>& autn = request.autn->v;
  const auto amf_field = static_cast<AmfField>(autn[6] << 8 | autn[7]);
  const AkaVector mask = aka->generate(*request.rand, 0, amf_field);
  std::array<uint8_t, 6> concealed{};
  Sqn sqn = 0;
  for (size_t i = 0; i < concealed.size(); ++i) {
    concealed[i] = autn[i];
    sqn = sqn << 8 | static_cast<uint8_t>(autn[i] ^ mask.ak.data()[i]);
  }
  const AkaVector vector = aka->generate(*request.rand, sqn, amf_field);
  if (!std::equal(vector.mac_a.begin(), vector.mac_a.end(), autn.begin() + 8)) {
    return refuse(nas::MmCause::mac_failure);
  }
  if ((amf_field & 0x8000) == 0) {
    return refuse(nas::MmCause::non_5g_authentication_unacceptable);
  }
  if (sqn >> 5 <= sqn_ms >> 5 || refuse_challenge) {
    GSTACK_ASSERT(make_auts);
    failure.auts = make_auts(*request.rand, sqn_ms);
    return refuse(nas::MmCause::synch_failure);
  }
  sqn_ms = sqn;
  const Key256 kausf = derive_kausf(vector.ck, vector.ik, kSnn, concealed);
  new_kamf_ = derive_kamf(derive_kseaf(kausf, kSnn), supi, 0);
  nas::AuthenticationResponse response;
  response.res_star =
      derive_res_star(vector.ck, vector.ik, kSnn, *request.rand, vector.res.bytes());
  if (wrong_response) {
    response.res_star = derive_res_star(vector.ik, vector.ck, kSnn, *request.rand, {});
  }
  return send(encode(response));
}

// 5.4.2.3, 5.4.2.5
std::optional<Bytes> TestUe::take_security(BytesView pdu) {
  const auto command = last<nas::SecurityModeCommand>(*this);
  const auto refuse = [&](nas::MmCause cause) {
    return send(encode(nas::SecurityModeReject{cause}));
  };
  if (!new_kamf_) {
    return refuse(nas::MmCause::security_mode_rejected);
  }
  NasEnd context(*new_kamf_, static_cast<IntegrityAlg>(command.algorithms.integrity),
                 static_cast<CipherAlg>(command.algorithms.ciphering), first_count);
  if (!context.unprotect(pdu)) {
    return refuse(nas::MmCause::security_mode_rejected);
  }
  if (command.replayed_ue_security_capability != capability && !ignores_replayed_capability) {
    return refuse(nas::MmCause::ue_security_capabilities_mismatch);
  }
  security = context;
  ngksi = command.ngksi.value;
  kamf = *new_kamf_;
  secure = true;
  nas::SecurityModeComplete complete;
  if (command.imeisv_request == nas::ImeisvRequest::requested) {
    complete.imeisv = nas::Imeisv{*nas::Text<16>::from("3534900698733190")};
  }
  if (request_was_plain_ || (command.additional_information &&
                             command.additional_information->retransmit_initial_message)) {
    complete.nas_message_container = BytesView(last_request_);
  }
  if (change_complete) {
    change_complete(complete);
  }
  request_was_plain_ = false;
  return security->protect(encode(complete), SecurityHeader::integrity_ciphered_new_context);
}

// ---- FakeN2

void FakeN2::send_nas(ConnectionId id, BytesView nas) {
  GSTACK_ASSERT(!released(id));
  check_unprotected(nas);
  downlink[id.value].emplace_back(nas.begin(), nas.end());
}

void FakeN2::setup_context(ConnectionId id, const ContextSetup& setup) {
  GSTACK_ASSERT(!released(id));
  setups.push_back({id, setup});
  if (!setup.nas.empty()) {
    send_nas(id, setup.nas);
  }
  for (const SessionSetup& session : setup.sessions) {
    if (!session.nas.empty()) {
      send_nas(id, session.nas);
    }
  }
}

void FakeN2::update_key(ConnectionId id, const Key256& kgnb,
                        const nas::UeSecurityCapability& capability) {
  GSTACK_ASSERT(!released(id));
  key_updates.push_back({id, kgnb, capability});
}

void FakeN2::release(ConnectionId id, NgapCause cause) {
  GSTACK_ASSERT(!released(id));
  releases.push_back({id, cause});
}

void FakeN2::setup_sessions(ConnectionId id, BytesView nas,
                            const std::vector<SessionSetup>& sessions, const BitRates& ue_ambr) {
  GSTACK_ASSERT(!released(id));
  session_setups.push_back({id, sessions, ue_ambr});
  if (!nas.empty()) {
    send_nas(id, nas);
  }
  for (const SessionSetup& session : sessions) {
    if (!session.nas.empty()) {
      send_nas(id, session.nas);
    }
  }
}

void FakeN2::release_sessions(ConnectionId id, BytesView nas,
                              const std::vector<SessionRelease>& sessions) {
  GSTACK_ASSERT(!released(id));
  session_releases.push_back({id, sessions});
  if (!nas.empty()) {
    send_nas(id, nas);
  }
}

void FakeN2::modify_sessions(ConnectionId id, const std::vector<SessionModify>& sessions) {
  GSTACK_ASSERT(!released(id));
  modifications.push_back({id, sessions});
  for (const SessionModify& session : sessions) {
    if (!session.nas.empty()) {
      send_nas(id, session.nas);
    }
  }
}

bool FakeN2::released(ConnectionId id) const {
  return std::any_of(releases.begin(), releases.end(),
                     [&](const Release& release) { return release.id == id; });
}

// ---- FakeProcedures

void FakeProcedures::on_service_request(Connection& c, const nas::ServiceRequest&) {
  ++service_requests;
  if (c.ue != nullptr && c.ue->registered) {
    if (answers_service_requests) {
      c.gmm.send_with_resources(c, nas::ServiceAccept{}, {});
    }
    return;
  }
  nas::ServiceReject reject;
  reject.cause = nas::MmCause::ue_identity_not_derived;
  c.gmm.send(c, reject);
  c.gmm.close(c, n2_cause::kNasUnspecified, AnReleaseCause::other);
}

void FakeProcedures::on_deregistration_request(Connection& c,
                                               const nas::UeDeregistrationRequest& request) {
  ++deregistration_requests;
  if (!request.deregistration_type.switch_off) {
    c.gmm.send(c, nas::UeDeregistrationAccept{});
  }
  if (c.ue != nullptr) {
    c.gmm.deregister(*c.ue, SmReleaseCause::ue_deregistered);
  }
  c.gmm.close(c, n2_cause::kNasDeregister, AnReleaseCause::other);
}

void FakeProcedures::on_deregistration_accept(Connection& c) {
  c.gmm.deregister(*c.ue, SmReleaseCause::ue_deregistered);
  c.gmm.close(c, n2_cause::kNasDeregister, AnReleaseCause::other);
}

void FakeProcedures::on_configuration_update_complete(Connection& c) {
  c.gmm.finish_procedure(c, State::registered);
}

void FakeProcedures::on_procedure_failed(Connection& c, State state) {
  failed.push_back(state);
  if (state == State::deregistration) {
    on_deregistration_accept(c);
  }
}

Bytes FakeProcedures::first_message(UeContext&, uint8_t id, std::optional<Bytes> n1) {
  if (const auto it = kept.find(id); it != kept.end()) {
    n1 = it->second;
  }
  if (!n1) {
    return {};
  }
  nas::DlNasTransport message;
  message.payload = BytesView(*n1);
  message.pdu_session_id = id;
  return encode(message);
}

// ---- FakeVoice

void FakeVoice::start_check(Connection& c) {
  ++started;
  if (answer_at_once) {
    on_check_response(c, true);
  }
}

void FakeVoice::on_check_response(Connection& c, bool ims_voice_supported) {
  c.ue->ims_voice_supported = ims_voice_supported;
  c.gmm.voice_known(c);
}

// ---- Network

namespace {

GmmConfig with_plmn(GmmConfig config) {
  config.plmn = kPlmn;
  GSTACK_ASSERT(validate(config));
  return config;
}

}  // namespace

Network::Network(GmmConfig config, RandomSource random)
    : wheel(Gmm::timers(config), std::chrono::nanoseconds(10ms).count(), 0),
      gmm(with_plmn(std::move(config)), udm, ausf, smf, n2, wheel, random) {
  gmm.set_procedures(&procedures);
  gmm.set_voice(&voice);
}

void Network::initial(ConnectionId id, Bytes pdu, const nas::Tai& tai) {
  gmm.on_initial_ue_message(id, {pdu, tai, 3});
}

void Network::uplink(ConnectionId id, Bytes pdu, const nas::Tai& tai) {
  gmm.on_uplink_nas(id, pdu, tai);
}

std::optional<Bytes> Network::next(ConnectionId id) {
  std::deque<Bytes>& queue = n2.downlink[id.value];
  if (queue.empty()) {
    return std::nullopt;
  }
  Bytes pdu = std::move(queue.front());
  queue.pop_front();
  return pdu;
}

bool Network::step(ConnectionId id, TestUe& ue) {
  const std::optional<Bytes> pdu = next(id);
  if (!pdu) {
    return false;
  }
  if (const std::optional<Bytes> answer = ue.receive(*pdu)) {
    uplink(id, *answer);
  }
  return true;
}

void Network::run(ConnectionId id, TestUe& ue) {
  const auto gnb_answers = [&] {
    const Connection* c = gmm.find(id);
    if (c != nullptr && c->access_stratum == AccessStratum::requested) {
      gmm.on_context_setup(id, true);
      return true;
    }
    if (c != nullptr && c->access_stratum == AccessStratum::new_key_requested) {
      gmm.on_key_update(id, true);
      return true;
    }
    return false;
  };
  while (gnb_answers() || step(id, ue)) {
  }
}

std::optional<Bytes> Network::run_until(ConnectionId id, TestUe& ue, nas::MmType type) {
  while (const std::optional<Bytes> pdu = next(id)) {
    std::optional<Bytes> answer = ue.receive(*pdu);
    if (ue.received.back() == type) {
      return answer;
    }
    if (answer) {
      uplink(id, *answer);
    }
  }
  GSTACK_ASSERT(false && "the UE did not get the message");
}

void Network::advance(std::chrono::milliseconds time) {
  const int64_t end = now_ns_ + std::chrono::nanoseconds(time).count();
  // A timer that expires starts the next one from there.
  while (wheel.next_expiry_ns() <= end) {
    now_ns_ = std::max(now_ns_, wheel.next_expiry_ns());
    wheel.advance(now_ns_);
  }
  now_ns_ = end;
  wheel.advance(now_ns_);
}

SmContextRef Network::add_session(const Supi& supi, uint8_t pdu_session_id) {
  const Bytes n1{0x2E, pdu_session_id, 1, 0xC1, 0xFF, 0xFF};
  CreateSmContext request;
  request.key = {supi, pdu_session_id};
  request.n1 = n1;
  const SmContextRef ref = *smf.create_sm_context(request).ref;
  UpdateSmContext update;
  N2SetupResponse response;
  response.dl = {{0x7F000002}, 0x2000U + pdu_session_id};
  update.n2 = response;
  smf.update_sm_context(ref, update);
  gmm.find(supi)->sessions[pdu_session_id] = {ref, SNssai{}};
  return ref;
}

std::string hex(BytesView octets) {
  constexpr std::string_view kDigits = "0123456789ABCDEF";
  std::string text;
  for (const uint8_t octet : octets) {
    text += kDigits[octet >> 4];
    text += kDigits[octet & 0xF];
  }
  return text;
}

}  // namespace gstack::core::amf::test
