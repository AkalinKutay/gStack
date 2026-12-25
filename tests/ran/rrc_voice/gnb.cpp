#include "tests/ran/rrc_voice/gnb.h"

#include <gtest/gtest.h>
#include <sys/epoll.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <set>
#include <stdexcept>

#include "tests/ran/rrc_codec/support.h"

namespace gstack::ran::rrc::test {
namespace {

using namespace ngap::test;

constexpr unsigned kIePair = 2;  // the two identifiers of a UE come first

std::unique_ptr<FdNotifier> make_notifier() { return std::move(FdNotifier::create()).value(); }

NgapConfig node() {
  NgapConfig config = make_node();
  config.gnb_id = 1;  // of make_test_cell()
  config.gnb_id_bits = 22;
  return config;
}

Octets of_key(const KeyOctets& key) { return {key.begin(), key.end()}; }

}  // namespace

// --- FarEnds ------------------------------------------------------------------------------------

FarEnds::FarEnds(uint16_t bandwidth_mhz) : epoll_(epoll_create1(EPOLL_CLOEXEC)) {
  ngap_.emplace(make_test_cell(bandwidth_mhz), node(), [this](int fd) {
    epoll_event event{};
    event.events = EPOLLIN;
    if (epoll_ctl(epoll_, EPOLL_CTL_ADD, fd, &event) != 0) throw std::runtime_error("epoll_ctl");
  });
}

FarEnds::~FarEnds() {
  ngap_.reset();
  ::close(epoll_);
}

// --- Gnb ----------------------------------------------------------------------------------------

Gnb::Gnb(const Options& options)
    : FarEnds(options.bandwidth_mhz),
      Network(options, &*ngap_),
      ran_up_wake(make_notifier()),
      ran_cp_wake(make_notifier()),
      events(rings->up_evt, *ran_cp_wake),
      n3(events),
      drb_pdcp(make_drb_pdcp_factory(
          PdcpSide::Gnb,
          {.out = rings->dl_sdu, .packets = *up_packets_, .large_packets = *up_large_},
          {.drbs = 64, .tx_sdus = 2048, .tx_large_sdus = 64, .rx_copies = 64})),
      ran_up(std::move(RanUp::create({.pdcp = *drb_pdcp,
                                      .sdap = *sdap,
                                      .n3 = n3,
                                      .events = events,
                                      .up_cmd = rings->up_cmd,
                                      .ul_sdu = rings->ul_sdu,
                                      .rlc_status = rings->rlc_status,
                                      .dl_sdu = rings->dl_sdu,
                                      .wake = *ran_up_wake,
                                      .clock = clock()}))
                 .value()) {
  ngap_->set_rrc(rrc.get());
}

Gnb::~Gnb() = default;

void Gnb::run_up() {
  for (int turns = 0; ran_up->run_once(); ++turns) {
    GSTACK_ASSERT(turns < 100'000 && "test: ran-up does not come to rest");
  }
  bring_data_to_ues();
}

bool Gnb::run_n2() {
  epoll_event event{};
  const bool readable = epoll_wait(epoll_, &event, 1, 0) > 0;
  if (readable) ngap_->on_readable();
  ngap_->tick(1000 * now_ms);
  amf.poll();
  return bring_data_to_ues() || readable;
}

// ran-slot as far as the DRBs of the UEs go: what it has taken from dl_sdu arrives, and RLC says
// so.
bool Gnb::bring_data_to_ues() {
  for (const TestUe* const ue : attached_) air.follow(*ue);
  const bool any = dl_seen_ < slot.dl_sdu.size();
  while (dl_seen_ < slot.dl_sdu.size()) {
    const fakes::FakeSlot::DlMessage message = slot.dl_sdu[dl_seen_++];
    const auto to = std::find_if(attached_.begin(), attached_.end(),
                                 [&](const TestUe* ue) { return ue->key == message.bearer.ue; });
    if (to == attached_.end()) continue;
    const auto drb = static_cast<DrbId>(message.bearer.lcid - drb_lcid(0));
    if (std::optional<Bytes> sdu = air.receive(**to, drb, message.pdu)) {
      at_ues.push_back({.ue = *to, .drb = drb, .sdu = std::move(*sdu)});
    }
    const auto report = [&](RlcStatus::Type type, uint32_t value) {
      GSTACK_ASSERT(
          rings->rlc_status.try_push({.type = type, .bearer = message.bearer, .value = value}));
    };
    if (acknowledges_data) report(RlcStatus::Type::Delivered, message.pdcp_sn);
    report(RlcStatus::Type::TxFill, 0);
  }
  return any;
}

bool Gnb::run_until(const std::function<bool()>& done) {
  const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(20);
  for (;;) {
    run();
    if (done()) return true;
    if (std::chrono::steady_clock::now() > end) return false;
    epoll_event event{};
    epoll_wait(epoll_, &event, 1, 1);  // SCTP needs its own time
  }
}

// An answer to what the AMF has just sent comes first, so nothing else is on the way after it.
void Gnb::settle() {
  int quiet = 0;
  run_until([&] {
    epoll_event event{};
    quiet = epoll_wait(epoll_, &event, 1, 1) > 0 ? 0 : quiet + 1;
    return quiet > 5;
  });
}

// --- The AMF ------------------------------------------------------------------------------------

void Gnb::go_on_air() {
  // First: after a refused attempt NGAP waits a second, and only pass() makes time go on.
  amf.listen();
  pass(10);
  rrc->set_radio(true);
  ASSERT_TRUE(run_until([&] { return !amf.received.empty(); }));
  EXPECT_EQ(parse(amf.received.front().octets).value_or(Pdu{}).procedure, procedure::kNgSetup);
  amf.received.clear();
  Per name, guamis, plmns;
  name.bits(0, 1).bits(3 - 1, 8).octets({'a', 'm', 'f'});
  guamis.number(0, 1).bits(0, 3);
  put_guami(guamis, kPlmn, 1, 1, 0);
  plmns.bits(0, 4).bits(0, 2).octets(kPlmn).number(0, 2).bits(0, 2);
  put(plmns, Slice{1, {}});
  amf.send(0, Pdu{kSuccessful,
                  procedure::kNgSetup,
                  kReject,
                  {{ie::kAmfName, kReject, name.done()},
                   {ie::kServedGuamis, kReject, guamis.done()},
                   {ie::kRelativeCapacity, kIgnore, {0xFF}},
                   {ie::kPlmnSupport, kReject, plmns.done()}}});
  ASSERT_TRUE(run_until([&] { return slot.cell_running() && slot.admission.has_value(); }));
}

void Gnb::amf_sends(const TestUe& ue, uint8_t procedure, uint8_t criticality,
                    const std::vector<Ie>& ies) {
  Pdu pdu{kInitiating,
          procedure,
          criticality,
          {{ie::kAmfUeId, kReject, amf_id(amf_id_of(ue))},
           {ie::kRanUeId, kReject, ran_id(ran_id_of(ue))}}};
  pdu.ies.insert(pdu.ies.end(), ies.begin(), ies.end());
  amf.send(stream_of(ue), pdu);
}

void Gnb::amf_sends(const TestUe& ue, const Octets& message) {
  amf.send(stream_of(ue), kPpid, message);
}

Amf::Message Gnb::next_raw(const TestUe& ue) {
  const auto is_for_ue = [&](const Amf::Message& message) {
    return message.stream == stream_of(ue);
  };
  if (!run_until(
          [&] { return std::any_of(amf.received.begin(), amf.received.end(), is_for_ue); })) {
    ADD_FAILURE() << "no message from the gNB";
    return {};
  }
  const auto it = std::find_if(amf.received.begin(), amf.received.end(), is_for_ue);
  Amf::Message message = std::move(*it);
  amf.received.erase(it);
  return message;
}

Pdu Gnb::next(const TestUe& ue) {
  Pdu pdu = parse(next_raw(ue).octets).value_or(Pdu{});
  EXPECT_GE(pdu.ies.size(), kIePair);
  EXPECT_EQ(pdu.value(ie::kAmfUeId), amf_id(amf_id_of(ue)));
  EXPECT_EQ(pdu.value(ie::kRanUeId), ran_id(ran_id_of(ue)));
  return pdu;
}

bool Gnb::is_silent(const TestUe& ue) {
  settle();
  return std::none_of(amf.received.begin(), amf.received.end(),
                      [&](const Amf::Message& message) { return message.stream == stream_of(ue); });
}

TestUe& Gnb::attach() {
  if (!slot.cell_running()) go_on_air();
  TestUe& ue = add_ue();
  attached_.push_back(&ue);
  ue.connect();
  if (!run_until([&] { return !amf.received.empty(); })) throw std::runtime_error("no UE");
  const Pdu initial = parse(amf.received.front().octets).value_or(Pdu{});
  amf.received.pop_front();
  EXPECT_EQ(initial.procedure, procedure::kInitialUeMessage);
  uint32_t value = 0;  // behind the octet with its length
  const Octets id = initial.value(ie::kRanUeId);
  for (size_t i = 1; i < id.size(); ++i) value = value << 8 | id[i];
  EXPECT_EQ(id, ran_id(value));
  const uint64_t next_id = ids_.size() + 1;
  ids_[&ue] = {.amf = next_id, .ran = value};

  Per guami, security;
  put_guami(guami, kPlmn, 1, 1, 0);
  security.bits(0, 2);
  for (const unsigned algorithms : {0xE000U, 0xE000U, 0U, 0U}) {
    security.bits(0, 1).bits(algorithms, 16);
  }
  amf_sends(ue, procedure::kInitialContextSetup, kReject,
            {{ie::kGuami, kReject, guami.done()},
             {ie::kAllowedNssai, kReject, {0x00, 0x01}},
             {ie::kSecurityCapabilities, kReject, security.done()},
             {ie::kSecurityKey, kReject, of_key(ue.k_gnb)}});
  EXPECT_EQ(next(ue).procedure, procedure::kCapabilityInfo);
  EXPECT_EQ(next(ue).procedure, procedure::kInitialContextSetup);

  const Octets sessions = sessions_to_set_up(
      {{kInternet, setup_transfer({.qfi = kDataQfi, .five_qi = 9}, {{127, 0, 0, 1}, 0x1001}, false),
        Octets{0x7E, 0x01}},
       {kIms, setup_transfer({.qfi = kSignallingQfi, .five_qi = 5}, {{127, 0, 0, 1}, 0x1002}, true),
        Octets{0x7E, 0x02}}});
  amf_sends(ue, procedure::kSessionSetup, kReject,
            {{ie::kSessionsSetup, kReject, sessions},
             {ie::kUeAmbr, kIgnore, ambr(1'000'000'000, 500'000'000)}});
  const Pdu done = next(ue);
  EXPECT_EQ(done.procedure, procedure::kSessionSetup);
  EXPECT_FALSE(done.value(ie::kSessionsSet).empty());
  EXPECT_TRUE(done.value(ie::kSessionsFailedSetup).empty());
  if (ue.drbs.size() != 2) throw std::runtime_error("the UE did not get its sessions");
  return ue;
}

void Gnb::request_modify(const TestUe& ue, const Octets& transfer, const Bytes& nas,
                         PduSessionId session) {
  const std::optional<Octets> message = nas.empty() ? std::nullopt : std::optional<Octets>(nas);
  amf_sends(ue, procedure::kSessionModify, kReject,
            {{ie::kSessionsModify, kReject, sessions_to_modify({{session, transfer, message}})}});
}

void Gnb::request_new_key(TestUe& ue, const KeyOctets& k_gnb) {
  ue.next_k_gnb = k_gnb;
  amf_sends(ue, procedure::kContextModification, kReject,
            {{ie::kSecurityKey, kReject, of_key(k_gnb)}});
}

Octets Gnb::modify_answer(const TestUe& ue, bool ok) {
  const Pdu pdu = next(ue);
  EXPECT_EQ(pdu.type, kSuccessful);
  EXPECT_EQ(pdu.procedure, procedure::kSessionModify);
  EXPECT_TRUE(pdu.value(ok ? ie::kSessionsFailedModify : ie::kSessionsModified).empty());
  return pdu.value(ok ? ie::kSessionsModified : ie::kSessionsFailedModify);
}

// --- Calls --------------------------------------------------------------------------------------

bool Gnb::start_call(TestUe& ue, const N2Flow& flow) {
  const size_t drbs = ue.drbs.size();
  const Bytes nas{0x7E, 0x51, static_cast<uint8_t>(flow.qfi)};
  request_modify(ue, modify_transfer({flow}, {}), nas);
  const Pdu pdu = next(ue);
  EXPECT_EQ(pdu.procedure, procedure::kSessionModify);
  if (pdu.value(ie::kSessionsModified).empty()) {
    EXPECT_EQ(pdu.value(ie::kSessionsFailedModify),
              session_list({{kIms, unsuccessful_transfer(kNoRadioResources)}}));
    EXPECT_EQ(ue.drbs.size(), drbs);
    EXPECT_NE(ue.nas.back(), nas) << "TS 38.413 8.2.3.2";
    return false;
  }
  EXPECT_EQ(pdu.value(ie::kSessionsModified),
            session_list({{kIms, modify_response_transfer({flow.qfi})}}));
  EXPECT_EQ(ue.nas.back(), nas);
  const std::optional<DrbId> drb = drb_of(ue, kIms, static_cast<Qfi>(flow.qfi));
  EXPECT_TRUE(drb && !ue.drbs.at(*drb).am);
  EXPECT_EQ(ue.drbs.size(), drbs + 1);
  return true;
}

void Gnb::end_call(TestUe& ue, unsigned qfi) {
  request_modify(ue, modify_transfer({}, {qfi}), {0x7E, 0x52});
  EXPECT_EQ(modify_answer(ue, true), session_list({{kIms, modify_response_transfer({})}}));
  EXPECT_FALSE(drb_of(ue, kIms, static_cast<Qfi>(qfi)));
  settle();  // a key refresh may follow
}

std::optional<DrbId> Gnb::drb_of(const TestUe& ue, PduSessionId session, Qfi qfi) {
  for (const auto& [id, drb] : ue.drbs) {
    if (drb.session == session && drb.flows.contains(qfi)) return id;
  }
  return std::nullopt;
}

// --- Data ---------------------------------------------------------------------------------------

Bytes Gnb::next_sdu(size_t octets) {
  Bytes sdu(octets, 0x45);
  ++sdus_;
  for (size_t i = 0; i < 4; ++i) sdu.at(1 + i) = static_cast<uint8_t>(sdus_ >> (8 * i));
  return sdu;
}

void Gnb::send_dl(const TestUe& ue, PduSessionId session, Qfi qfi, const Bytes& sdu) {
  constexpr uint32_t kHeadroom = 128;  // of n3_port.h
  n3.deliver(ue.key, session, qfi, up_packets_.buffer(sdu, kHeadroom));
}

void Gnb::send_ul(const TestUe& ue, PduSessionId session, Qfi qfi, const Bytes& sdu) {
  const std::optional<DrbId> drb = drb_of(ue, session, qfi);
  ASSERT_TRUE(drb) << "test: the UE does not have the flow";
  const Lcid lcid = drb_lcid(*drb);
  const uint16_t epoch = slot.ue(ue.key).bearers.at(lcid).epoch;
  BufferPtr pdu = ran.buffer(air.send(ue, *drb, qfi, sdu));
  ASSERT_TRUE(rings->ul_sdu.try_push({.bearer = {.ue = ue.key, .lcid = lcid, .epoch = epoch},
                                      .sdu = pdu.release(),
                                      .barrier = false}));
}

void Gnb::talk(TestUe& ue, int count) {
  std::vector<std::pair<PduSessionId, Qfi>> flows;
  for (const auto& [id, drb] : ue.drbs) {
    for (const Qfi qfi : drb.flows) flows.emplace_back(drb.session, qfi);
  }
  for (int i = 0; i < count; ++i) {
    for (const auto& [session, qfi] : flows) {
      const Bytes to_ue = next_sdu(), to_upf = next_sdu();
      const size_t at_ue = at_ues.size(), at_upf = n3.sent.size();
      send_dl(ue, session, qfi, to_ue);
      send_ul(ue, session, qfi, to_upf);
      run();
      // Tests send a lot in no time, and ran-up gives N3 only so many packets in a ms.
      if (n3.sent.size() == at_upf) pass(10);
      ASSERT_EQ(at_ues.size(), at_ue + 1) << "session " << int{session} << ", QFI " << int{qfi};
      EXPECT_EQ(at_ues.back().ue, &ue);
      EXPECT_EQ(at_ues.back().drb, drb_of(ue, session, qfi));
      EXPECT_EQ(at_ues.back().sdu, to_ue);
      ASSERT_EQ(n3.sent.size(), at_upf + 1) << "session " << int{session} << ", QFI " << int{qfi};
      EXPECT_EQ(n3.sent.back().ue, ue.key);
      EXPECT_EQ(n3.sent.back().session, session);
      EXPECT_EQ(n3.sent.back().qfi, qfi);
      EXPECT_EQ(n3.sent.back().sdu, to_upf);
    }
  }
}

KeyOctets key_of(uint8_t seed) {
  KeyOctets key{};
  for (size_t i = 0; i < key.size(); ++i) key.at(i) = static_cast<uint8_t>(seed + 5 * i);
  return key;
}

}  // namespace gstack::ran::rrc::test
