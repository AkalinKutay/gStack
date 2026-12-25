#include "tests/ran/rrc_ue/network.h"

#include <algorithm>
#include <functional>
#include <map>
#include <stdexcept>
#include <string>
#include <utility>

#include "ran/mac/dci/dci_sizes.h"
#include "ran/pdcp/pdcp.h"
#include "ran/rrc/codec/broadcast.h"
#include "tests/ran/rrc_codec/support.h"

namespace gstack::ran::rrc::test {
namespace {

constexpr uint32_t kPacketBytes = 2304, kLargeBytes = 9344;  // ran-protocols.md 9.1
constexpr uint32_t kSlotSamples = 11520, kSampleRate = 23'040'000;

}  // namespace

// --- PDCP under the eyes of 9.5 ---------------------------------------------------------------

// Between the start of a key refresh and its barrier one message goes out, on SRB1. No two messages
// have the same key and COUNT. An entity does not end inside of its own call.
class Network::CheckedPdcp final : public ISrbPdcpFactory {
 public:
  explicit CheckedPdcp(ISrbPdcpFactory& real) : real_(real) {}

  std::unique_ptr<ISrbPdcp> create(const BearerId& bearer, ISrbSink& sink) override {
    return std::make_unique<Entity>(bearer, real_.create(bearer, sink));
  }

 private:
  class Entity final : public ISrbPdcp {
   public:
    Entity(const BearerId& bearer, std::unique_ptr<ISrbPdcp> real)
        : bearer_(bearer), real_(std::move(real)) {}
    ~Entity() override { GSTACK_ASSERT(!busy_ && "PDCP ends inside of its own call"); }

    uint32_t send(BufferPtr message) override {
      GSTACK_ASSERT((!refresh_ || (bearer_.lcid == 1 && !sent_)) &&
                    "a second message before the barrier of a key refresh");
      sent_ = refresh_.has_value();
      if (key_ != 0) {
        const auto octets = message.bytes();
        const auto [before, is_new] =
            messages_.try_emplace({key_, count_}, octets.begin(), octets.end());
        GSTACK_ASSERT((is_new || std::equal(octets.begin(), octets.end(), before->second.begin(),
                                            before->second.end())) &&
                      "two messages with one key and COUNT (TS 38.331 5.3.1.2)");
      }
      ++count_;
      return real_->send(std::move(message));
    }
    void on_sdu(const RlcRxSdu& sdu) override {
      if (sdu.barrier && refresh_ == sdu.bearer.epoch) {
        refresh_.reset();
        key_ = next_key_;
        count_ = 0;
      }
      busy_ = true;
      real_->on_sdu(sdu);
      busy_ = false;
    }
    void set_tx_security(const SecurityConfig& config) override {
      key_ = name_of(config);
      real_->set_tx_security(config);
    }
    void set_rx_security(const SecurityConfig& config) override { real_->set_rx_security(config); }
    void reestablish(uint16_t epoch, const SecurityConfig& config, bool at_barrier) override {
      refresh_ = at_barrier ? std::optional(epoch) : std::nullopt;
      sent_ = false;
      (at_barrier ? next_key_ : key_) = name_of(config);
      if (!at_barrier) count_ = 0;
      real_->reestablish(epoch, config, at_barrier);
    }

   private:
    // No copy of the key: wipe_test looks for those. 0: no security
    static size_t name_of(const SecurityConfig& config) {
      const std::string key(config.k_int.begin(), config.k_int.end());
      return config.integrity ? std::hash<std::string>{}(key) | 1 : 0;
    }

    BearerId bearer_;
    std::unique_ptr<ISrbPdcp> real_;
    std::optional<uint16_t> refresh_;
    bool sent_ = false, busy_ = false;
    size_t key_ = 0, next_key_ = 0;
    uint32_t count_ = 0;
    std::map<std::pair<size_t, uint32_t>, Bytes> messages_;
  };

  ISrbPdcpFactory& real_;
};

// --- Network ----------------------------------------------------------------------------------

Network::Options Network::defaults() {
  Options options;
  options.rrc.inactivity_timer_ms = 10'000;
  options.rrc.procedure_guard_ms = 1000;
  options.rrc.gbr_load_limit = 0.7F;
  for (const NeaId nea : {NeaId::Nea2, NeaId::Nea1}) options.rrc.cipher_order.push_back(nea);
  for (const NiaId nia : {NiaId::Nia2, NiaId::Nia1}) options.rrc.integrity_order.push_back(nia);
  options.options.n3_address = {.bytes = {127, 0, 0, 2}, .len = 4};
  return options;
}

Network::Network(const Options& options, INgap* other_ngap)
    : packet_memory_(BufferPool::required_bytes(kPacketBytes, options.blocks)),
      large_memory_(BufferPool::required_bytes(kLargeBytes, options.large_blocks)),
      packets(BufferPool::create("pkt_cp", kPacketBytes, options.blocks, packet_memory_).value()),
      large_packets(
          BufferPool::create("pkt_cp_large", kLargeBytes, options.large_blocks, large_memory_)
              .value()),
      cell(make_test_cell(options.bandwidth_mhz)),
      clock_(SlotClock::Mode::stepped, kSampleRate, kSlotSamples, 0) {
  packets->bind_owner();
  large_packets->bind_owner();
  cell.phy.max_ue = options.max_ue;
  cell.phy.sample_rate_hz = kSampleRate;  // whatever the bandwidth: only the clock uses it
  pdcp_ = make_srb_pdcp_factory(PdcpSide::Gnb, rings->dl_srb, *packets, *large_packets);
  // The UEs have buffers of their own, so that a test can take away those of RRC.
  for (size_t i = 0; i < ue_pools_.size(); ++i) {
    const uint32_t bytes = i == 0 ? kPacketBytes : kLargeBytes;
    ue_memory_[i] = AlignedVector<std::byte>(BufferPool::required_bytes(bytes, 256));
    ue_pools_[i] = BufferPool::create("ues", bytes, 256, ue_memory_[i]).value();
    ue_pools_[i]->bind_owner();
  }
  ue_pdcp_ = make_srb_pdcp_factory(PdcpSide::Ue, ul_of_ues_, *ue_pools_[0], *ue_pools_[1]);
  checked_pdcp_ = std::make_unique<CheckedPdcp>(*pdcp_);
  mib_ = encode_mib(cell).value();
  sib1_ = encode_sib1(cell, options.options.si).value();
  clock_.observe(0);
  rrc = std::make_unique<Rrc>(cell, options.rrc, options.options,
                              RrcPorts{.l2_cmd = rings->l2_cmd,
                                       .up_cmd = rings->up_cmd,
                                       .configs = *configs,
                                       .packets = *packets,
                                       .large_packets = *large_packets,
                                       .srb_pdcp = *checked_pdcp_,
                                       .ngap = other_ngap != nullptr ? *other_ngap : ngap,
                                       .clock = clock_});
  ngap.set_rrc(rrc.get());
}

Network::~Network() = default;

BufferPtr Network::buffer(std::span<const uint8_t> bytes) {
  constexpr uint32_t kFront = 8, kBehind = 4;
  const bool small = bytes.size() + kFront + kBehind <= kPacketBytes;
  BufferPtr buffer = ue_pools_[small ? 0 : 1]->try_acquire();
  GSTACK_ASSERT(buffer && "test: the UEs have no buffer left");
  buffer.set_window(kFront, static_cast<uint32_t>(bytes.size()));
  std::copy(bytes.begin(), bytes.end(), buffer.bytes().begin());
  return buffer;
}

void Network::hand_over_downlink() {
  while (ccch_seen_ < slot.ccch.size()) {
    const fakes::FakeSlot::Ccch message = slot.ccch[ccch_seen_++];
    const auto to = by_tc_rnti_.find(message.tc_rnti);
    if (to != by_tc_rnti_.end()) to->second->on_ccch(message);
  }
  while (srb_seen_ < slot.dl_srb.size()) {
    const fakes::FakeSlot::DlMessage message = slot.dl_srb[srb_seen_++];
    const auto to = std::find_if(ues_.begin(), ues_.end(),
                                 [&](const auto& ue) { return ue->key == message.bearer.ue; });
    if (to != ues_.end()) (*to)->on_pdu(message.bearer.lcid, message.pdu);
  }
}

void Network::run() {
  bool busy = true;
  for (int round = 0; busy; ++round) {
    GSTACK_ASSERT(round < 1000 && "test: the threads do not come to rest");
    const size_t for_up = rings->up_cmd.size() + rings->rlc_status.size() + rings->ul_sdu.size();
    busy = rings->l2_cmd.size() + rings->dl_srb.size() > 0 || (for_up > 0 && !up_stands_still);
    slot.run();
    if (!up_stands_still && round % (up_lag + 1) == up_lag) run_up();
    hand_over_downlink();
    busy = run_cp() || busy;
    busy = run_n2() || busy;
  }
}

bool Network::run_cp() {
  bool busy = false;
  // rings.h: what a UE has sent before an event comes first.
  const auto empty_ul_srb = [&] {
    RlcRxSdu sdu{};
    while (rings->ul_srb.try_pop(sdu)) {
      busy = true;
      rrc->on_ul_srb(sdu);
    }
  };
  L2Event event{};
  while (rings->l2_evt.try_pop(event)) {
    busy = true;
    empty_ul_srb();
    rrc->on_l2(event);
  }
  empty_ul_srb();
  UpEvent up_event{};
  while (rings->up_evt.try_pop(up_event)) {
    busy = true;
    rrc->on_up(up_event);
  }
  return busy;
}

void Network::pass(uint32_t ms) {
  run();
  for (const uint64_t end = now_ms + ms; now_ms < end;) {
    now_ms = std::min(now_ms + 10, end);
    clock_.observe(static_cast<SampleTime>(now_ms) * (kSampleRate / 1000));
    rrc->tick(1000 * now_ms);
    run();
  }
}

void Network::start() {
  pass(10);
  rrc->set_radio(true);
  ngap.deliver({kNoUe, AmfAvailable{Guami{cell.plmn, 1, 1, 0}, {}}});
  run();
  ASSERT_TRUE(slot.cell_running());
}

TestUe& Network::add_ue() {
  ues_.push_back(std::make_unique<TestUe>(*this));
  TestUe& ue = *ues_.back();
  ue.capability = full_capability();
  for (size_t i = 0; i < ue.k_gnb.size(); ++i) {
    ue.k_gnb[i] = static_cast<uint8_t>(17 * ues_.size() + 3 * i);
  }
  return ue;
}

void Network::deliver(TestUe& ue, decltype(NgapToRrc::msg) message) {
  ngap.deliver({ue.key, std::move(message)});
}

void Network::secure(TestUe& ue, std::vector<SessionSetup> sessions, Bytes nas) {
  ue.connect();
  run();
  ASSERT_TRUE(ngap.knows(ue.key));
  context_setup(ue, std::move(sessions), std::move(nas));
}

void Network::context_setup(TestUe& ue, std::vector<SessionSetup> sessions, Bytes nas) {
  ContextSetupRequest request{};
  request.guami = {cell.plmn, 1, 1, 0};
  request.security = {.nea_mask = 0xE000, .nia_mask = 0xE000};
  request.k_gnb = ue.k_gnb;
  request.ue_ambr = Ambr{1'000'000'000, 500'000'000};
  request.sessions = std::move(sessions);
  request.nas = std::move(nas);
  deliver(ue, std::move(request));
  run();
}

QosFlowSetup Network::flow(Qfi qfi, uint8_t five_qi) {
  // TS 23.501 V17.15.0 Table 5.7.4-1, CN PDB 20 ms
  struct Row {
    uint8_t priority;
    bool gbr;
    uint16_t pdb_ms;
    uint8_t per_exponent;
  };
  static const std::map<uint8_t, Row> kRows{{1, {20, true, 100, 2}},  {2, {40, true, 150, 3}},
                                            {3, {30, true, 50, 3}},   {4, {50, true, 300, 6}},
                                            {5, {10, false, 100, 6}}, {6, {60, false, 300, 6}},
                                            {7, {70, false, 100, 3}}, {8, {80, false, 300, 6}},
                                            {9, {90, false, 300, 6}}, {82, {19, true, 10, 4}}};
  const Row& row = kRows.at(five_qi);
  QosFlowSetup flow{};
  flow.qfi = qfi;
  flow.qos.five_qi = five_qi;
  flow.qos.priority_level = row.priority;
  flow.qos.gbr = row.gbr;
  flow.qos.an_pdb_ms = static_cast<uint16_t>(row.pdb_ms > 20 ? row.pdb_ms - 20 : row.pdb_ms - 1);
  flow.qos.averaging_ms = row.gbr ? 2000 : 0;
  flow.qos.per_scalar = 1;
  flow.qos.per_exponent = row.per_exponent;
  flow.arp = {.priority = 8, .can_preempt = false, .preemptable = false};
  return flow;
}

QosFlowSetup Network::voice(Qfi qfi, uint64_t bits_per_s) {
  QosFlowSetup voice = flow(qfi, 1);
  voice.qos.gfbr_dl = voice.qos.gfbr_ul = bits_per_s;
  voice.qos.mfbr_dl = voice.qos.mfbr_ul = 2 * bits_per_s;
  return voice;
}

SessionSetup Network::session(PduSessionId id, std::vector<QosFlowSetup> flows, Bytes nas) {
  SessionSetup session{};
  session.id = id;
  session.snssai = {.sst = 1, .has_sd = false, .sd = 0};
  session.type = PduSessionType::Ipv4;
  session.ul = {.peer = {.bytes = {127, 0, 0, 1}, .len = 4}, .teid = 0x1000U + id};
  if (std::any_of(flows.begin(), flows.end(), [](const auto& flow) { return !flow.qos.gbr; })) {
    session.ambr = Ambr{100'000'000, 50'000'000};
  }
  session.flows = std::move(flows);
  session.nas = std::move(nas);
  return session;
}

void Network::set_up_session(TestUe& ue, PduSessionId id, std::vector<QosFlowSetup> flows) {
  deliver(ue, SessionSetupRequest{{session(id, std::move(flows), {0x7E, id})}, std::nullopt, {}});
  run();
}

TestUe& Network::active_ue() {
  if (!slot.cell_running()) start();
  TestUe& ue = add_ue();
  secure(ue);
  set_up_session(ue, 1, {flow(9, 9)});
  EXPECT_EQ(state(ue), UeState::Active);
  EXPECT_TRUE(consistent(ue));
  return ue;
}

void Network::send_event(TestUe& ue, L2Event::Type type,
                         const std::function<void(L2Event&)>& fill) {
  L2Event event{};
  event.type = type;
  event.ue = ue.key;
  if (fill) fill(event);
  slot.send_event(event);
}

void Network::fail_link(TestUe& ue, L2Event::RlfCause cause) {
  send_event(ue, L2Event::Type::RadioLinkFailure,
             [&](L2Event& event) { event.rlf = {.cause = cause, .lcid = 1, .epoch = 0}; });
  run();
}

void Network::send_up_event(TestUe& ue, UpEvent::Type type, PduSessionId session, DrbId drb,
                            uint32_t value) {
  UpEvent event{};
  event.type = type;
  event.ue = ue.key;
  event.session = session;
  event.drb = drb;
  if (type == UpEvent::Type::Activity) {
    event.activity.idle_ms = value;
  } else {
    event.count = value;
  }
  up.send_event(event);
  run();
}

void Network::audit(TestUe& ue, const std::string& name, const Bytes& octets) {
  if (!audits) return;
  auto it = audits_.find(&ue);
  if (it == audits_.end()) it = audits_.try_emplace(&ue, mib_, sib1_).first;
  ran::test::DciAudit& audit = it->second;
  if (name == "rrcReestablishment") return audit.on_reestablishment();
  if (name == "rrcSetup") {
    audit.on_setup(octets);
  } else {
    audit.on_reconfiguration(octets);
  }
  const fakes::FakeSlot::Ue& at_slot = slot.ue(ue.key);
  const uint16_t config = at_slot.prepared != kNoUeConfig ? at_slot.prepared : at_slot.active;
  EXPECT_TRUE(audit.agrees(cell, configs->view(config))) << name;
}

testing::AssertionResult Network::consistent(TestUe& ue) const {
  const auto fail = [] { return testing::AssertionFailure(); };
  if (!slot.knows(ue.key)) return fail() << "ran-slot does not know the UE";
  const fakes::FakeSlot::Ue& at_slot = slot.ue(ue.key);
  if (at_slot.c_rnti != ue.c_rnti) return fail() << "C-RNTI";
  if (at_slot.prepared != kNoUeConfig) return fail() << "a configuration that is not active";
  if (at_slot.refresh) return fail() << "a key refresh waits";
  std::set<Lcid> expected{1}, found, configured;
  if (ue.srb2) expected.insert(2);
  for (const auto& [id, drb] : ue.drbs) expected.insert(drb_lcid(id));
  for (const auto& [lcid, bearer] : at_slot.bearers) {
    found.insert(lcid);
    if (!bearer.dl_open) return fail() << "the DL of LCID " << int{lcid} << " is closed";
  }
  if (found != expected) return fail() << "other bearers in ran-slot than in the UE";
  for (const LogicalChannelConfig& channel : configs->view(at_slot.active).channels) {
    configured.insert(channel.lcid);
    if (channel.drb == 0) continue;
    const TestUe::UeDrb& drb = ue.drbs.at(channel.drb);
    if ((channel.rlc.mode == RlcConfig::Mode::Am) != drb.am) return fail() << "RLC mode";
    if (channel.integrity != drb.integrity) return fail() << "integrity in ran-slot";
  }
  if (configured != expected) return fail() << "other channels in the configuration";
  if (ue.drbs.empty()) return testing::AssertionSuccess();

  if (!up.knows(ue.key)) return fail() << "ran-up does not know the UE";
  const fakes::FakeUp::Ue& at_up = up.ue(ue.key);
  if (at_up.drbs.size() != ue.drbs.size()) return fail() << "other DRBs in ran-up";
  std::set<PduSessionId> sessions;
  for (const auto& [id, drb] : ue.drbs) {
    const auto it = at_up.drbs.find(id);
    if (it == at_up.drbs.end()) return fail() << "ran-up has no DRB " << int{id};
    const fakes::FakeUp::Drb& other = it->second;
    uint64_t mask = 0;
    for (const Qfi qfi : drb.flows) mask |= uint64_t{1} << qfi;
    if (other.session != drb.session || other.sdap.qfi_mask != mask ||
        other.sdap.default_drb != drb.default_drb || other.sdap.ul_header != drb.ul_header ||
        other.pdcp.sn_bits != drb.sn_bits || other.pdcp.rlc_am != drb.am) {
      return fail() << "DRB " << int{id} << " is another one in ran-up";
    }
    if (!other.waiting.empty() || other.tx_epoch != other.rx_epoch ||
        at_slot.bearers.at(drb_lcid(id)).epoch != other.tx_epoch) {
      return fail() << "DRB " << int{id} << ": epoch";
    }
    for (const SecurityConfig& security : {other.tx_security, other.rx_security}) {
      if (security.cipher != drb.cipher || security.integrity != drb.integrity) {
        return fail() << "DRB " << int{id} << ": protection";
      }
      if ((security.cipher && security.k_enc != drb.keys.up_enc) ||
          (security.integrity && security.k_int != drb.keys.up_int)) {
        return fail() << "DRB " << int{id} << ": another key than in the UE";
      }
    }
    sessions.insert(drb.session);
  }
  std::set<PduSessionId> at_ngap;
  for (const auto& [id, flows] : ngap.ue(ue.key).sessions) at_ngap.insert(id);
  if (at_ngap != sessions) return fail() << "other PDU sessions in NGAP than in the UE";
  std::set<PduSessionId> tunnels;
  for (const auto& [id, tunnel] : at_up.sessions) tunnels.insert(id);
  if (tunnels != sessions) return fail() << "other PDU sessions in ran-up than in the UE";
  return testing::AssertionSuccess();
}

testing::AssertionResult Network::empty() {
  if (rrc->ue_count() + slot.ue_count() + up.ue_count() + ngap.ue_count() != 0) {
    return testing::AssertionFailure()
           << "UEs left: RRC " << rrc->ue_count() << ", ran-slot " << slot.ue_count() << ", ran-up "
           << up.ue_count() << ", NGAP " << ngap.ue_count();
  }
  std::vector<uint16_t> all;
  while (all.size() < kUeConfigs) {
    const uint16_t config = configs->acquire();
    if (config == kNoUeConfig) break;
    all.push_back(config);
  }
  for (const uint16_t config : all) configs->release(config);
  if (all.size() != kUeConfigs) {
    return testing::AssertionFailure() << kUeConfigs - all.size() << " configurations are lost";
  }
  return testing::AssertionSuccess();
}

std::vector<L2Command::Type> Network::l2_commands_since(size_t place) const {
  std::vector<L2Command::Type> types;
  for (size_t i = place; i < slot.commands.size(); ++i) types.push_back(slot.commands[i].type);
  return types;
}

Bytes full_capability() { return uplink("capability_full"); }
Bytes minimal_capability() { return uplink("capability_minimal"); }

}  // namespace gstack::ran::rrc::test
