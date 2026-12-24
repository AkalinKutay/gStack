#include "tests/core/smf_session/support.h"

#include <algorithm>
#include <stdexcept>

namespace gstack::core::smf::test {
namespace {

constexpr int64_t kSecond = 1'000'000'000;

std::vector<Qfi> to_vector(const FlowList& flows) { return {flows.begin(), flows.end()}; }
std::vector<Qfi> to_vector(const FailedList& flows) {
  std::vector<Qfi> out;
  for (const FailedFlow& flow : flows) {
    out.push_back(flow.qfi);
  }
  return out;
}

}  // namespace

Bytes from_hex(std::string_view hex) {
  std::string digits(hex);
  std::erase(digits, ' ');
  if (digits.size() % 2 != 0) {
    throw std::invalid_argument("odd number of hex digits");
  }
  Bytes out;
  for (size_t i = 0; i < digits.size(); i += 2) {
    out.push_back(static_cast<uint8_t>(std::stoul(digits.substr(i, 2), nullptr, 16)));
  }
  return out;
}

std::string to_hex(BytesView octets) {
  constexpr std::string_view kDigits = "0123456789abcdef";
  std::string out;
  for (const uint8_t octet : octets) {
    out += kDigits[octet >> 4];
    out += kDigits[octet & 15U];
  }
  return out;
}

std::pair<int, int> release_cause(const std::optional<N2SmRequest>& n2) {
  const auto* const command = n2 ? std::get_if<N2ReleaseCommand>(&*n2) : nullptr;
  if (command == nullptr) {
    ADD_FAILURE() << "no release command";
    return {-1, -1};
  }
  return {command->cause.group, command->cause.value};
}

nas::DownlinkSm decode(const std::optional<Bytes>& n1) {
  if (!n1) {
    ADD_FAILURE() << "no N1 message";
    return {};
  }
  const nas::Decoded<nas::DownlinkSm> decoded = nas::decode_downlink_sm(*n1);
  EXPECT_TRUE(decoded) << to_hex(*n1);
  EXPECT_TRUE(decoded.ignored.empty()) << to_hex(*n1);
  return decoded ? *decoded.message : nas::DownlinkSm{};
}

QosFlow voice_flow(uint64_t rate) {
  return {2, 1, {2, true, false}, GbrRates{{rate, rate}, {rate, rate}}};
}

Modification add_voice(uint64_t rate, uint8_t id) {
  Modification out;
  nas::QosRule rule;
  rule.id = id;
  nas::PacketFilter filter;
  filter.id = 1;
  filter.direction = nas::FilterDirection::uplink;
  filter.remote_ipv4 = nas::Ipv4Range{{0x0A2E0009}};
  filter.protocol = uint8_t{17};
  filter.remote_port = nas::PortRange{50000, 50000};
  rule.filters.push_back(filter);
  rule.precedence = uint8_t{10};
  rule.qfi = Qfi{id};
  out.rules.push_back(rule);
  nas::QosFlowDescription flow;
  flow.qfi = id;
  flow.five_qi = uint8_t{1};
  flow.gfbr_ul = flow.gfbr_dl = flow.mfbr_ul = flow.mfbr_dl = rate;
  out.flow_descriptions.push_back(flow);
  out.add_or_modify.push_back(voice_flow(rate));
  out.add_or_modify.back().qfi = id;
  return out;
}

Modification remove_voice(OnIdle on_idle) {
  Modification out;
  out.on_idle = on_idle;
  nas::QosRule rule;
  rule.id = 2;
  rule.operation = nas::QosRuleOperation::remove;
  out.rules.push_back(rule);
  nas::QosFlowDescription flow;
  flow.qfi = 2;
  flow.operation = nas::QosFlowOperation::remove;
  out.flow_descriptions.push_back(flow);
  out.release.push_back({2, {2, 0}});
  return out;
}

// ---- RecordingObserver ----

void RecordingObserver::on_flows_answered(SmContextRef ref, ModificationId id,
                                          const FlowList& accepted, const FailedList& failed) {
  core_.record_event("SessionObserver.on_flows_answered");
  answered.push_back({ref, id, to_vector(accepted), to_vector(failed)});
}
void RecordingObserver::on_modification_finished(SmContextRef ref, ModificationId id,
                                                 ModificationOutcome outcome) {
  core_.record_event("SessionObserver.on_modification_finished");
  finished.push_back({ref, id, outcome});
}
void RecordingObserver::on_flows_lost(SmContextRef, const std::vector<Qfi>& flows) {
  core_.record_event("SessionObserver.on_flows_lost");
  lost.push_back(flows);
}
void RecordingObserver::on_user_plane(SmContextRef, UpChange change) {
  core_.record_event("SessionObserver.on_user_plane");
  user_plane.push_back(change);
}
void RecordingObserver::on_session_released(SmContextRef ref, const PduSessionKey& key, bool ims,
                                            std::optional<SmReleaseCause> cause) {
  core_.record_event("SessionObserver.on_session_released");
  released.push_back({ref, key, ims, cause});
}

// ---- World ----

SmfConfig default_config() {
  SmfConfig config;
  config.dnns.resize(2);
  config.dnns[0].name = "internet";
  config.dnns[0].pool = {kInternetNet, 16};
  config.dnns[0].tun_address = {kInternetNet.addr + 1};
  config.dnns[1].name = "ims";
  config.dnns[1].pool = {kImsNet, 16};
  config.dnns[1].tun_address = kPcscf;
  config.dnns[1].pcscf = kPcscf;
  config.dns = {{0x08080808}, {0x08080404}};
  config.ue_mtu = 1500;
  config.ims_enabled = true;
  return config;
}

World::World(SmfConfig config) : smf_(std::move(config), {core_, timers_, udm_, pcf_, upf_}) {
  smf_.set_amf(&amf_);
  smf_.set_observer(&observer_);
  udm_.add(fakes::make_ims_subscriber(kSupi.imsi));
}

World::~World() {
  // Events may refer to the SMF.
  core_.run_events();
}

CreateSmResponse World::create(Request request) {
  request.message.header = {request.key.pdu_session_id,
                            request.message.header.pti != 0 ? request.message.header.pti : kPti};
  const Bytes n1 = encode(request.message);
  const std::string dnn = request.dnn.empty() && request.key == kIms ? "ims" : request.dnn;
  CreateSmResponse created =
      smf_.create_sm_context({request.key, request.snssai, dnn, request.type, n1});
  if (created.ref) {
    amf_.attach(request.key, *created.ref);
  }
  return created;
}

SmContextRef World::establishing(const PduSessionKey& key) {
  Request request;
  request.key = key;
  const CreateSmResponse created = create(request);
  EXPECT_TRUE(created.ref);
  return created.ref.value_or(SmContextRef{});
}

SmContextRef World::open(const PduSessionKey& key) {
  const SmContextRef ref = establishing(key);
  const SmResponse response = accept_setup(ref, {session(ref).flows.front().qfi});
  EXPECT_FALSE(response.n1 || response.n2 || response.released);
  run_events();
  return ref;
}

SmContextRef World::idle(const PduSessionKey& key, AnReleaseCause cause) {
  const SmContextRef ref = open(key);
  deactivate(ref, cause);
  amf_.set_ue(kSupi, FakeAmfN1N2::Ue::idle);
  run_events();
  return ref;
}

SmResponse World::uplink(SmContextRef ref, const Bytes& n1) {
  UpdateSmContext update;
  update.n1 = n1;
  const fakes::FakeCore::DirectCall direct(core_);
  return smf_.update_sm_context(ref, update);
}

SmResponse World::report(SmContextRef ref, const N2SmReport& n2) {
  UpdateSmContext update;
  update.n2 = n2;
  const fakes::FakeCore::DirectCall direct(core_);
  return smf_.update_sm_context(ref, update);
}

SmResponse World::accept_setup(SmContextRef ref, std::initializer_list<Qfi> accepted,
                               std::initializer_list<Qfi> failed, GtpTunnel gnb) {
  N2SetupResponse response;
  response.dl = gnb;
  for (const Qfi qfi : accepted) {
    response.accepted.push_back(qfi);
  }
  for (const Qfi qfi : failed) {
    response.failed.push_back({qfi, {0, 22}});
  }
  return report(ref, response);
}

SmResponse World::activate(SmContextRef ref) {
  UpdateSmContext update;
  update.up = UpAction::activate;
  const fakes::FakeCore::DirectCall direct(core_);
  return smf_.update_sm_context(ref, update);
}

SmResponse World::deactivate(SmContextRef ref, AnReleaseCause cause) {
  UpdateSmContext update;
  update.up = UpAction::deactivate;
  update.release_cause = cause;
  const fakes::FakeCore::DirectCall direct(core_);
  return smf_.update_sm_context(ref, update);
}

// TS 24.501 V17.18.1 8.3: extended protocol discriminator, PDU session ID, PTI, message type and
// what the table of the message has
Bytes World::release_request(uint8_t psi, uint8_t pti) { return {0x2E, psi, pti, 0xD1}; }
Bytes World::release_complete(uint8_t psi, uint8_t pti) { return {0x2E, psi, pti, 0xD4}; }
Bytes World::modification_request(uint8_t psi, uint8_t pti) { return {0x2E, psi, pti, 0xC9}; }
Bytes World::modification_complete(uint8_t psi, uint8_t pti) { return {0x2E, psi, pti, 0xCC}; }
Bytes World::command_reject(uint8_t psi, uint8_t pti) { return {0x2E, psi, pti, 0xCD, 83}; }
Bytes World::status(nas::SmCause cause, uint8_t pti, uint8_t psi) {
  return {0x2E, psi, pti, 0xD6, static_cast<uint8_t>(cause)};
}

void World::use_up_timers() {
  TimerWheel::Handle handle;
  do {
    handle = timers_.start(
        1'000'000'000'000, [](void*, uint32_t) noexcept {}, nullptr, 0);
  } while (handle.generation != 0);
}

void World::pass_seconds(int seconds) {
  for (int i = 0; i < seconds; ++i) {
    now_ns_ += kSecond;
    timers_.advance(now_ns_);
    run_events();
  }
}

SmState World::state(SmContextRef ref) const {
  const Session* const session = smf_.find(ref);
  return session != nullptr ? session->state : SmState::inactive;
}

TunnelState World::tunnel(SmContextRef ref) const { return session(ref).tunnel; }

const Session& World::session(SmContextRef ref) const {
  const Session* const session = smf_.find(ref);
  GSTACK_ASSERT(session != nullptr && "no such session");
  return *session;
}

void World::expect_gone(SmContextRef ref, const PduSessionKey& key) {
  EXPECT_EQ(smf_.find(ref), nullptr);
  EXPECT_EQ(smf_.find(key), nullptr);
  EXPECT_EQ(upf_.session_count(), 0U);
  EXPECT_FALSE(pcf_.established(key));
  EXPECT_EQ(timers_.next_expiry_ns(), INT64_MAX);
}

}  // namespace gstack::core::smf::test
