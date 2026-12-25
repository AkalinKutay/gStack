#include "tests/ran/ngap_proc/support.h"

#include <sys/epoll.h>
#include <unistd.h>

#include <array>
#include <chrono>
#include <stdexcept>

namespace gstack::ran::ngap::test {

CellConfig make_cell() {
  CellConfig cell{};
  cell.plmn = {.mcc = 1, .mnc = 1, .mnc_digits = 2};
  cell.tac = kTac;
  cell.nr_cell_identity = 0x123456789;
  cell.slices.push_back({.sst = 1, .has_sd = false, .sd = 0});
  cell.slices.push_back({.sst = 2, .has_sd = true, .sd = 0x0A0B0C});
  cell.default_paging_cycle_frames = 128;
  return cell;
}

NgapConfig make_node() {
  return {.amf_address = {.bytes = {127, 0, 0, 1}, .len = 4},
          .local_address = {.bytes = {127, 0, 0, 2}, .len = 4},
          .amf_port = kPort,
          .gnb_id = 0x123456,
          .gnb_id_bits = 24,
          .ran_node_name = "gnb-1"};
}

Octets location(unsigned tac) {
  Per out;
  out.bits(1, 2).bits(0, 3).bits(0, 2).octets(kPlmn).bits(0x123456789, 36);
  put_tai(out, kPlmn, tac);
  return out.done();
}

// --- NgapTest ---------------------------------------------------------------------------------

NgapTest::NgapTest() : epoll_(epoll_create1(EPOLL_CLOEXEC)) {
  ngap.emplace(make_cell(), make_node(), [this](int fd) {
    epoll_event event{};
    event.events = EPOLLIN;
    if (epoll_ctl(epoll_, EPOLL_CTL_ADD, fd, &event) != 0) throw std::runtime_error("epoll_ctl");
    ++watched;
  });
  ngap->set_rrc(&rrc);
  rrc.set_ngap(&*ngap);
}

NgapTest::~NgapTest() {
  ngap.reset();
  ::close(epoll_);
}

void NgapTest::step(int wait_ms) {
  std::array<epoll_event, 4> events{};
  if (epoll_wait(epoll_, events.data(), static_cast<int>(events.size()), wait_ms) > 0) {
    ngap->on_readable();
  }
  ngap->tick(now_us);
  amf.poll();
}

bool NgapTest::run_until(const std::function<bool()>& done) {
  const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (!done()) {
    if (std::chrono::steady_clock::now() > end) return false;
    step();
  }
  return true;
}

void NgapTest::run_quietly() {
  for (int i = 0; i < 10; ++i) step();
}

void NgapTest::pass(uint64_t us) {
  now_us += us;
  ngap->tick(now_us);
}

Pdu NgapTest::next(uint16_t stream) {
  if (!run_until([&] { return !amf.received.empty(); })) {
    ADD_FAILURE() << "no message from the gNB";
    return {};
  }
  const Amf::Message message = std::move(amf.received.front());
  amf.received.pop_front();
  EXPECT_EQ(message.stream, stream);
  EXPECT_EQ(message.ppid, kPpid);
  const std::optional<Pdu> pdu = parse(message.octets);
  EXPECT_TRUE(pdu) << "not a message";
  return pdu.value_or(Pdu{});
}

void NgapTest::expect_silence() {
  run_quietly();
  EXPECT_EQ(amf.received.size(), 0U);
}

Pdu NgapTest::setup_response() const {
  const std::string name = "amf-1";
  Per amf_name, guamis, plmns;
  amf_name.bits(0, 1).bits(name.size() - 1, 8);
  amf_name.octets(Octets(name.begin(), name.end()));
  guamis.number(1, 1).bits(0, 3);  // two GUAMIs
  put_guami(guamis, kOtherPlmn, 1, 2, 3);
  guamis.bits(0, 3);
  put_guami(guamis, kPlmn, 0x81, 0x201, 0x21);
  plmns.bits(3 - 1, 4);
  for (const auto& [plmn, sst] : {std::pair{kOtherPlmn, 9U}, {kPlmn, 1U}, {kThirdPlmn, 8U}}) {
    plmns.bits(0, 2).octets(plmn).number(0, 2).bits(0, 2);
    put(plmns, Slice{sst, {}});
  }
  return {kSuccessful,
          procedure::kNgSetup,
          kReject,
          {{ie::kAmfName, kReject, amf_name.done()},
           {ie::kServedGuamis, kReject, guamis.done()},
           {ie::kRelativeCapacity, kIgnore, {0xFF}},
           {ie::kPlmnSupport, kReject, plmns.done()}}};
}

void NgapTest::set_up_ng() {
  const size_t before = count<AmfAvailable>();
  EXPECT_EQ(next().procedure, procedure::kNgSetup);
  amf.send(0, setup_response());
  ASSERT_TRUE(run_until([&] { return count<AmfAvailable>() > before; }));
  rrc_seen_ = rrc.from_ngap.size();
}

UeKey NgapTest::attach(uint16_t index, uint16_t generation) {
  const UeKey ue{UeIndex{index}, generation};
  rrc.attach({.ue = ue,
              .nas = {0x7E, 0x00, 0x41},
              .cause = EstablishmentCause::MoSignalling,
              .selected_plmn = make_cell().plmn,
              .tmsi = {},
              .amf_set = {}});
  if (!run_until([&] { return !amf.received.empty(); })) {
    ADD_FAILURE() << "no INITIAL UE MESSAGE";
    return ue;
  }
  const uint16_t stream = amf.received.front().stream;
  const Pdu message = next(stream);
  EXPECT_EQ(message.procedure, procedure::kInitialUeMessage);
  const Octets id = message.value(ie::kRanUeId);
  uint32_t value = 0;
  for (size_t i = 1; i < id.size(); ++i) value = value << 8 | id.at(i);
  EXPECT_EQ(id, ran_id(value));
  ran_ids_.at(index) = value;
  EXPECT_EQ(stream, stream_of(ue));
  return ue;
}

Pdu NgapTest::about(UeKey ue, uint8_t type, uint8_t code, uint8_t criticality,
                    const std::vector<Ie>& ies) const {
  Pdu pdu{type,
          code,
          criticality,
          {{ie::kAmfUeId, kReject, amf_id(amf_id_of(ue))},
           {ie::kRanUeId, kReject, ran_id(ran_id_of(ue))}}};
  pdu.ies.insert(pdu.ies.end(), ies.begin(), ies.end());
  return pdu;
}

Pdu NgapTest::answer(UeKey ue, uint8_t type, uint8_t code, uint8_t id_criticality,
                     const std::vector<Ie>& ies) const {
  // Class 1 procedures have criticality reject, those that the gNB starts here ignore (9.4.4).
  Pdu pdu = about(ue, type, code, type == kInitiating ? kIgnore : kReject, ies);
  pdu.ies.at(0).criticality = pdu.ies.at(1).criticality = id_criticality;
  return pdu;
}

void NgapTest::send_downlink_nas(UeKey ue, const Octets& message) {
  amf_sends(ue, about(ue, kInitiating, procedure::kDownlinkNas, kIgnore,
                      {{ie::kNasPdu, kReject, nas(message)}}));
  EXPECT_EQ(rrc_gets<DownlinkNas>().nas, message);
}

Pdu NgapTest::context_setup_request(UeKey ue, const std::vector<Ie>& more,
                                    std::optional<Octets> sessions) const {
  Per guami, security;
  put_guami(guami, kPlmn, 0x81, 0x201, 0x21);
  security.bits(0, 2);
  for (const unsigned algorithms : {0xE000U, 0x6000U, 0U, 0U}) {
    security.bits(0, 1).bits(algorithms, 16);
  }
  Octets key(32);
  for (size_t i = 0; i < key.size(); ++i) key.at(i) = static_cast<uint8_t>(i);
  std::vector<Ie> ies;
  if (sessions) ies.push_back({ie::kUeAmbr, kReject, ambr(300'000'000, 70'000)});
  ies.push_back({ie::kGuami, kReject, guami.done()});
  if (sessions) ies.push_back({ie::kSessionsSetupInContext, kReject, *sessions});
  ies.push_back({ie::kAllowedNssai, kReject, {0x00, 0x01}});
  ies.push_back({ie::kSecurityCapabilities, kReject, security.done()});
  ies.push_back({ie::kSecurityKey, kReject, key});
  ies.insert(ies.end(), more.begin(), more.end());
  return about(ue, kInitiating, procedure::kInitialContextSetup, kReject, ies);
}

Pdu NgapTest::release_command(uint64_t amf, std::optional<uint32_t> ran) {
  Per ids;
  if (ran) {
    ids.bits(0, 2).bits(0, 2);
    put_amf_id(ids, amf);
    put_ran_id(ids, *ran);
  } else {
    ids.bits(1, 2);
    put_amf_id(ids, amf);
  }
  return {kInitiating,
          procedure::kContextRelease,
          kReject,
          {{ie::kUeIds, kReject, ids.done()}, {ie::kCause, kIgnore, cause(kNasNormalRelease)}}};
}

Pdu NgapTest::error_indication(std::optional<uint64_t> amf, std::optional<uint32_t> ran, Cause why,
                               const std::optional<Diagnostics>& report) {
  Pdu pdu{kInitiating, procedure::kErrorIndication, kIgnore, {}};
  if (amf) pdu.ies.push_back({ie::kAmfUeId, kIgnore, amf_id(*amf)});
  if (ran) pdu.ies.push_back({ie::kRanUeId, kIgnore, ran_id(*ran)});
  pdu.ies.push_back({ie::kCause, kIgnore, cause(why)});
  if (report) pdu.ies.push_back({ie::kDiagnostics, kIgnore, diagnostics(*report)});
  return pdu;
}

Pdu NgapTest::gnb_reset(Cause why, const Connection& connection) {
  return {kInitiating,
          procedure::kNgReset,
          kReject,
          {{ie::kCause, kIgnore, cause(why)}, {ie::kResetType, kReject, reset_part({connection})}}};
}

UeKey NgapTest::make_active(uint16_t index, PduSessionId session) {
  const UeKey ue = attach(index);
  std::optional<Octets> sessions;
  if (session != 0) sessions = sessions_to_set_up({{session, setup_request_transfer(1)}});
  amf_sends(ue, context_setup_request(ue, {}, sessions));
  rrc_gets<ContextSetupRequest>();
  rrc.answer_next();
  EXPECT_EQ(next(stream_of(ue)).type, kSuccessful);
  return ue;
}

// --- Sessions ---------------------------------------------------------------------------------

Octets sessions_to_set_up(const std::vector<SessionItem>& sessions) {
  Per out;
  out.number(sessions.size() - 1, 1);
  for (const SessionItem& session : sessions) {
    out.bits(0, 1).bits(session.nas.has_value(), 1).bits(0, 1).number(session.id, 1);
    if (session.nas) out.string(*session.nas);
    put(out, Slice{1, {}});
    out.string(session.transfer);
  }
  return out.done();
}

Octets sessions_to_modify(const std::vector<SessionItem>& sessions, std::optional<Slice> slice) {
  Per out;
  out.number(sessions.size() - 1, 1);
  for (const SessionItem& session : sessions) {
    out.bits(0, 1).bits(session.nas.has_value(), 1).bits(slice.has_value(), 1);
    out.number(session.id, 1);
    if (session.nas) out.string(*session.nas);
    out.string(session.transfer);
    if (slice) {
      Per value;
      put(value, *slice);
      out.number(0, 2).number(148, 2).octets({kReject}).string(value.done());
    }
  }
  return out.done();
}

Octets session_list(const std::vector<std::pair<unsigned, Octets>>& sessions) {
  Per out;
  out.number(sessions.size() - 1, 1);
  for (const auto& [id, transfer] : sessions) out.bits(0, 2).number(id, 1).string(transfer);
  return out.done();
}

Octets session_ids(const std::vector<unsigned>& sessions) {
  Per out;
  out.number(sessions.size() - 1, 1);
  for (const unsigned id : sessions) out.bits(0, 2).number(id, 1);
  return out.done();
}

Octets setup_request_transfer(unsigned qfi) {
  Per tunnel, flows;
  put(tunnel, Tunnel{{10, 1, 2, 3}, 0x01020304});
  flows.bits(0, 6).bits(0, 3);
  put_qfi(flows, qfi);
  put_qos(flows);
  return container({{130, kReject, ambr(1'000'000'000, 200'000'000)},
                    {139, kReject, tunnel.done()},
                    {134, kReject, enumerated(0, 3)},  // ipv4
                    {136, kReject, flows.done()}});
}

Octets modify_request_transfer(const std::vector<unsigned>& add,
                               const std::vector<unsigned>& without_qos,
                               const std::vector<unsigned>& release, std::vector<Ie> ies) {
  if (!add.empty() || !without_qos.empty()) {
    Per flows;
    flows.bits(add.size() + without_qos.size() - 1, 6);
    for (const unsigned qfi : add) {
      flows.bits(0b0100, 4);
      put_qfi(flows, qfi);
      put_qos(flows);
    }
    for (const unsigned qfi : without_qos) {
      flows.bits(0, 4);
      put_qfi(flows, qfi);
    }
    ies.push_back({135, kReject, flows.done()});
  }
  if (!release.empty()) {
    std::vector<FailedFlow> flows;
    flows.reserve(release.size());
    for (const unsigned qfi : release) flows.push_back({qfi, kNasNormalRelease});
    Per list;
    put(list, flows);
    ies.push_back({137, kReject, list.done()});
  }
  return container(ies);
}

Octets cause_transfer(Cause cause) {
  Per out;
  out.bits(0, 2);
  put(out, cause);
  return out.done();
}

Octets setup_response_transfer(uint32_t teid, const std::vector<unsigned>& flows) {
  Per out;
  out.bits(0, 5).bits(0, 2);
  put(out, Tunnel{{127, 0, 0, 2}, teid});
  out.bits(flows.size() - 1, 6);
  for (const unsigned qfi : flows) {
    out.bits(0, 3);
    put_qfi(out, qfi);
  }
  return out.done();
}

Octets modify_response_transfer(const std::vector<unsigned>& flows,
                                const std::vector<FailedFlow>& failed) {
  Per out;
  out.bits(0, 3).bits(!flows.empty(), 1).bits(0, 1).bits(!failed.empty(), 1).bits(0, 1);
  if (!flows.empty()) {
    out.bits(flows.size() - 1, 6);
    for (const unsigned qfi : flows) {
      out.bits(0, 2);
      put_qfi(out, qfi);
    }
  }
  if (!failed.empty()) put(out, failed);
  return out.done();
}

Octets unsuccessful_transfer(Cause cause) {
  Per out;
  out.bits(0, 3);
  put(out, cause);
  return out.done();
}

}  // namespace gstack::ran::ngap::test
