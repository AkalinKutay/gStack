#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <utility>
#include <vector>

#include "tests/ran/fakes/fake_ngap.h"
#include "tests/ran/fakes/fake_slot.h"
#include "tests/ran/fakes/fake_srb_pdcp.h"
#include "tests/ran/fakes/fake_up.h"

// The procedures of ran-protocols.md 6 and 9.5, call by call through ran/api: Cp makes the calls of
// ran-cp in the order that the document gives, and the fakes at the other ends check it. The death
// tests break one rule each.
namespace gstack::ran::fakes {
namespace {

using Message = std::vector<uint8_t>;
using Command = L2Command::Type;
using Event = L2Event::Type;

constexpr UeKey kUe{UeIndex{0}, 1};
constexpr uint64_t kSrb1 = 1U << 1, kSrb2 = 1U << 2;
constexpr NgapCause kCause{NgapCause::Group::RadioNetwork, 0};

constexpr uint64_t bit(DrbId drb) { return uint64_t{1} << drb_lcid(drb); }

SecurityConfig security(uint8_t key, bool cipher = true) {
  SecurityConfig config{};
  config.nea = NeaId::Nea2;
  config.nia = NiaId::Nia2;
  config.cipher = cipher;
  config.integrity = true;
  config.k_enc.fill(key);
  config.k_int.fill(key);
  return config;
}

// What a real RRC holds for one UE, driven step by step by the tests.
class Cp final : public IRrc {
 public:
  Cp(FakeRan& ran, Rings& rings, UeConfigPool& configs, ISrbPdcpFactory& pdcp)
      : ran_(ran), rings_(rings), configs_(configs), pdcp_(pdcp) {}

  // --- Commands ---
  L2Command command(Command type, UeKey ue = kUe) {
    L2Command command{};
    command.type = type;
    command.seq = ++seq_;
    command.ue = ue;
    return command;
  }
  void write(const L2Command& command) { ASSERT_TRUE(rings_.l2_cmd.try_push(command)); }
  void write(Command type, const L2Command::Bearers& bearers) {
    L2Command c = command(type);
    c.bearers = bearers;
    write(c);
  }
  UpCommand up_command(UpCommand::Type type, PduSessionId session = 0, DrbId drb = 0) {
    UpCommand command{};
    command.type = type;
    command.seq = ++seq_;
    command.ue = kUe;
    command.session = session;
    command.drb = drb;
    return command;
  }
  void write(const UpCommand& command) { ASSERT_TRUE(rings_.up_cmd.try_push(command)); }

  uint16_t make_config(const std::set<DrbId>& drbs, bool srb2, uint16_t epoch) {
    const uint16_t index = configs_.acquire();
    EXPECT_NE(index, kNoUeConfig);
    UeL2Config& config = configs_.edit(index);
    const auto add = [&](Lcid lcid, DrbId drb) {
      LogicalChannelConfig channel{};
      channel.lcid = lcid;
      channel.drb = drb;
      channel.epoch = epoch;
      channel.rlc.mode = RlcConfig::Mode::Am;
      channel.rlc.sn_bits = drb == 0 ? 12 : 18;
      config.channels.push_back(channel);
    };
    add(1, 0);
    if (srb2) {
      add(2, 0);
    }
    for (const DrbId drb : drbs) {
      add(drb_lcid(drb), drb);
    }
    return index;
  }
  void configure(Command type, uint16_t config, Rnti c_rnti = 0) {
    L2Command c = command(type);
    c.ue_config = {.config = config, .c_rnti = c_rnti};
    write(c);
  }
  void add_session(PduSessionId session) {
    UpCommand c = up_command(UpCommand::Type::AddSession, session);
    c.tunnel = {.ul = {.peer = {.bytes = {127, 0, 0, 1}, .len = 4}, .teid = 5},
                .dl_teid = 100U + session};
    write(c);
  }
  void add_drb(PduSessionId session, DrbId drb, uint16_t epoch, Qfi qfi, bool is_default) {
    UpCommand c = up_command(UpCommand::Type::AddDrb, session, drb);
    c.drb_config.epoch = epoch;
    c.drb_config.pdcp.sn_bits = 18;
    c.drb_config.pdcp.rlc_am = true;
    c.drb_config.sdap = {.default_drb = is_default,
                         .ul_header = is_default,
                         .dl_header = false,
                         .qfi_mask = uint64_t{1} << qfi};
    c.drb_config.pdcp.sdap_ul_header = c.drb_config.sdap.ul_header;
    c.drb_config.sec = security(key_);
    write(c);
  }
  void reestablish_drb(PduSessionId session, DrbId drb, uint16_t epoch, uint8_t key) {
    UpCommand c = up_command(UpCommand::Type::ReestablishDrb, session, drb);
    c.reestablish = {.epoch = epoch, .sec = security(key)};
    write(c);
  }

  // --- The rings to ran-cp ---
  // rings.h: what the UE sent before an event is handled before it.
  void run() {
    L2Event event{};
    while (rings_.l2_evt.try_pop(event)) {
      empty_ul_srb();
      on_l2(event);
    }
    empty_ul_srb();
    UpEvent up{};
    while (rings_.up_evt.try_pop(up)) {
      on_up(up);
    }
  }
  void empty_ul_srb() {
    RlcRxSdu sdu{};
    while (rings_.ul_srb.try_pop(sdu)) {
      on_ul_srb(sdu);
    }
  }

  uint32_t send(Lcid lcid, const Message& message) {
    return srb.at(lcid)->send(ran_.buffer(message, 32));
  }

  void on_ngap(const NgapToRrc& message) override { from_ngap.push_back(message); }
  void on_l2(const L2Event& event) override {
    if (event.type == Event::UlCcch) {
      ccch = copy_of(BufferPtr::adopt(event.ul_ccch.sdu).bytes());
      tc_rnti = event.ul_ccch.tc_rnti;
      received_before_ccch = received.size();
    } else if (event.type == Event::ConfigReleased) {
      configs_.release(event.config);
      ++configs_back;
    }
    events.push_back(event);
  }
  void on_ul_srb(const RlcRxSdu& sdu) override {
    const auto it = srb.find(sdu.bearer.lcid);
    if (it == srb.end()) {
      BufferPtr::adopt(sdu.sdu);
      return;
    }
    it->second->on_sdu(sdu);
  }
  void on_up(const UpEvent& event) override { up_events.push_back(event); }
  void tick(uint64_t) override {}
  void set_radio(bool) override {}
  void set_admission(bool) override {}
  void on_srb_sdu(UeKey, Lcid lcid, const BufferView& message) override {
    received.emplace_back(lcid, copy_of(message.bytes()));
    if (on_message) {
      on_message(message.bytes()[0]);
    }
  }
  void on_srb_integrity_failure(UeKey, Lcid) override { ++integrity_failures; }
  void on_srb_stuck(UeKey, Lcid) override { ADD_FAILURE(); }

  std::unique_ptr<ISrbPdcp> make_srb(Lcid lcid, uint16_t epoch) {
    return pdcp_.create({.ue = kUe, .lcid = lcid, .epoch = epoch}, *this);
  }

  std::map<Lcid, std::unique_ptr<ISrbPdcp>> srb;
  std::vector<NgapToRrc> from_ngap;
  std::vector<L2Event> events;
  std::vector<UpEvent> up_events;
  std::vector<std::pair<Lcid, Message>> received;
  std::function<void(uint8_t)> on_message;
  Message ccch;
  Rnti tc_rnti = 0;
  size_t received_before_ccch = 0, configs_back = 0;
  int integrity_failures = 0;
  uint8_t key_ = 0xA;

 private:
  FakeRan& ran_;
  Rings& rings_;
  UeConfigPool& configs_;
  ISrbPdcpFactory& pdcp_;
  uint32_t seq_ = 0;
};

class ProceduresTest : public testing::Test {
 protected:
  ProceduresTest() { ngap_.set_rrc(&cp_); }

  // All threads until nobody has anything left to do.
  void run() {
    for (int i = 0; i < 4; ++i) {
      slot_.run();
      up_.run();
      cp_.run();
    }
  }

  void start_cell() {
    L2Command mib = cp_.command(Command::SetMib, kNoUe);
    mib.mib = 0x812345;
    cp_.write(mib);
    L2Command sib1 = cp_.command(Command::SetSystemInfo, kNoUe);
    sib1.system_info = {.index = 0,
                        .period_frames = 0,
                        .window_slots = 0,
                        .at_next_period = false,
                        .sdu = ran_.buffer(Message{1}).release()};
    cp_.write(sib1);
    L2Command open = cp_.command(Command::SetAdmission, kNoUe);
    open.admission = {.ra_enabled = true, .backoff_index = 0xFF};
    cp_.write(open);
    cp_.write(cp_.command(Command::StartCell, kNoUe));
    run();
  }

  Rnti ccch_request(const Message& request) {
    const Rnti tc_rnti = slot_.send_ccch(request);
    run();
    EXPECT_EQ(cp_.tc_rnti, tc_rnti);
    EXPECT_EQ(cp_.ccch, request);
    return tc_rnti;
  }
  void respond_ccch(UeKey ue, Rnti tc_rnti, bool reject) {
    L2Command answer = cp_.command(Command::CcchResponse, ue);
    answer.ccch = {
        .tc_rnti = tc_rnti, .release_rnti = reject, .sdu = ran_.buffer(Message{0x20}).release()};
    cp_.write(answer);
  }
  // 6.3, steps 5-8
  void connect() {
    const Rnti tc_rnti = ccch_request({0x10});
    cp_.srb[1] = cp_.make_srb(1, 1);
    cp_.configure(Command::AddUe, cp_.make_config({}, false, 1), tc_rnti);
    respond_ccch(kUe, tc_rnti, false);
    run();
    EXPECT_EQ(slot_.ccch.back().ue, kUe);
    uplink(1, 0, {}, {0x30});  // RRCSetupComplete
    run();
    EXPECT_EQ(cp_.received.back(), (std::pair<Lcid, Message>{1, {0x30}}));
    InitialUeInfo info{};
    info.ue = kUe;
    info.nas = {1};
    ngap_.initial_ue(info);
  }
  // Steps 10-12
  void secure() {
    ngap_.deliver({kUe, ContextSetupRequest{}});
    ISrbPdcp& srb1 = *cp_.srb.at(1);
    srb1.set_tx_security(security(cp_.key_, false));
    srb1.set_rx_security(security(cp_.key_, false));
    cp_.send(1, {0x40});  // SecurityModeCommand
    srb1.set_tx_security(security(cp_.key_));
    run();
    EXPECT_EQ(downlink().integrity, cp_.key_);
    EXPECT_EQ(downlink().cipher, std::nullopt);
    cp_.on_message = [&](uint8_t type) {
      if (type == 0x41) {
        srb1.set_rx_security(security(cp_.key_));
      }
    };
    uplink(1, 1, false, {0x41});  // SecurityModeComplete
    uplink(1, 2, true, {0x42});   // UECapabilityInformation
    run();
    cp_.on_message = nullptr;
    EXPECT_EQ(cp_.received.back().second, Message{0x42});
    EXPECT_EQ(cp_.integrity_failures, 0);
    ngap_.radio_capability(kUe, Message{0x42});
    ngap_.context_setup_result({kUe, true, {}, {}});
    rx_sn_ = {{1, 3}, {2, 0}};
  }
  // Steps 19-22: SRB2 and the default DRB of a PDU session
  void set_up_session() {
    SessionSetup session{};
    session.id = 1;
    session.flows.push_back({.qfi = 9, .qos = {}, .arp = {}});
    ngap_.deliver({kUe, SessionSetupRequest{{session}, {}, {}}});
    cp_.srb[2] = cp_.make_srb(2, 2);
    cp_.srb[2]->set_tx_security(security(cp_.key_));
    cp_.srb[2]->set_rx_security(security(cp_.key_));
    cp_.configure(Command::ReconfigureUe, cp_.make_config({1}, true, 2));
    cp_.add_session(1);
    cp_.add_drb(1, 1, 2, 9, true);
    cp_.send(1, {0x50});  // RRCReconfiguration
    run();
    EXPECT_FALSE(slot_.ue(kUe).bearers.at(4).dl_open);
    complete({0x51});
    cp_.write(cp_.command(Command::ActivateConfig));
    cp_.write(Command::ResumeBearers, {.lcid_mask = kSrb2 | bit(1),
                                       .resume_mask = 0,
                                       .epoch = 2,
                                       .rnti = 0,
                                       .on_arrival = false});
    run();
    EXPECT_TRUE(slot_.ue(kUe).bearers.at(4).dl_open);
    SessionResult result{};
    result.id = 1;
    result.ok = true;
    result.dl = {.peer = {.bytes = {127, 0, 0, 2}, .len = 4}, .teid = 101};
    result.flows = {9};
    ngap_.session_setup_result({kUe, {result}});
  }
  void connected_with_session() {
    start_cell();
    connect();
    secure();
    set_up_session();
  }
  // DRB 2 with the one flow QFI 1; no RRC message, which other tests show.
  void add_flow_drb(uint16_t epoch) {
    cp_.configure(Command::ReconfigureUe, cp_.make_config({1, 2}, true, epoch));
    cp_.add_drb(1, 2, epoch, 1, false);
    cp_.write(cp_.command(Command::ActivateConfig));
    run();
  }
  void remove_flow_drb(uint16_t epoch) {
    cp_.configure(Command::ReconfigureUe, cp_.make_config({1}, true, epoch));
    cp_.write(cp_.command(Command::ActivateConfig));
    UpCommand remove = cp_.up_command(UpCommand::Type::RemoveDrb, 1, 2);
    remove.epoch = epoch;
    cp_.write(remove);
    cp_.write(
        Command::RemoveBearers,
        {.lcid_mask = bit(2), .resume_mask = 0, .epoch = epoch, .rnti = 0, .on_arrival = false});
    run();
  }
  // DRB 1 goes, DRB 2 has its flows.
  void remove_replaced_drb(uint16_t epoch) {
    cp_.configure(Command::ReconfigureUe, cp_.make_config({2}, true, epoch));
    cp_.write(cp_.command(Command::ActivateConfig));
    UpCommand remove = cp_.up_command(UpCommand::Type::RemoveDrb, 1, 1);
    remove.epoch = epoch;
    cp_.write(remove);
    cp_.write(
        Command::RemoveBearers,
        {.lcid_mask = bit(1), .resume_mask = 0, .epoch = epoch, .rnti = 0, .on_arrival = false});
    run();
  }
  // 9.5, step 1: up_cmd, then l2_cmd, then dl_srb
  void start_refresh(uint16_t epoch, uint8_t key, Rnti rnti) {
    for (const auto& [drb, state] : up_.ue(kUe).drbs) {
      cp_.reestablish_drb(1, drb, epoch, key);
    }
    uint64_t all = 0;
    for (const auto& [lcid, bearer] : slot_.ue(kUe).bearers) {
      all |= uint64_t{1} << lcid;
    }
    cp_.write(
        Command::QuiesceBearers,
        {.lcid_mask = all, .resume_mask = 0, .epoch = epoch, .rnti = rnti, .on_arrival = true});
    for (auto& [lcid, srb] : cp_.srb) {
      srb->reestablish(epoch, security(key), true);
    }
    cp_.send(1, {0x60});  // RRCReconfiguration with sync
  }

  // 6.5 and 9.5: up to the RRCReestablishment, which goes out before the barrier is back
  void reestablish(uint16_t epoch, uint8_t key, Rnti tc_rnti) {
    cp_.reestablish_drb(1, 1, epoch, key);
    cp_.write(Command::QuiesceBearers, {.lcid_mask = kSrb1 | kSrb2 | bit(1),
                                        .resume_mask = kSrb1,
                                        .epoch = epoch,
                                        .rnti = tc_rnti,
                                        .on_arrival = false});
    cp_.srb.at(1)->reestablish(epoch, security(key, false), false);
    cp_.srb.at(2)->reestablish(epoch, security(key), false);
    cp_.send(1, {0x21});
    cp_.srb.at(1)->set_tx_security(security(key));
    cp_.srb.at(1)->set_rx_security(security(key));
    ue_key_ = key;
    rx_sn_ = {{1, 0}, {2, 0}};
  }
  static L2Event link_failure(L2Event::RlfCause cause) {
    L2Event event{};
    event.type = Event::RadioLinkFailure;
    event.ue = kUe;
    event.rlf = {.cause = cause, .lcid = 0, .epoch = 0};
    return event;
  }

  // An UL message with the key of the UE. cipher: nullopt before AS security.
  void uplink(Lcid lcid, uint16_t sn, std::optional<bool> cipher, const Message& message) {
    ToySrbPdu pdu{.sn = sn, .cipher = {}, .integrity = {}, .message = message};
    if (cipher) {
      pdu.integrity = ue_key_;
      pdu.cipher = *cipher ? std::optional{ue_key_} : std::nullopt;
    }
    slot_.send_srb(kUe, lcid, encode(pdu));
  }
  void complete(const Message& message) {
    uplink(1, rx_sn_[1]++, true, message);
    run();
    EXPECT_EQ(cp_.received.back(), (std::pair<Lcid, Message>{1, message}));
  }
  ToySrbPdu downlink() { return decode_srb_pdu(slot_.dl_srb.back().pdu); }

  FakeRan ran_;
  std::unique_ptr<Rings> rings_ = std::make_unique<Rings>();
  std::unique_ptr<UeConfigPool> configs_ = std::make_unique<UeConfigPool>();
  FakeSlot slot_{ran_, *rings_, *configs_};
  FakeUp up_{ran_, *rings_};
  FakeSrbPdcp pdcp_{ran_, *rings_};
  FakeNgap ngap_{ran_};
  Cp cp_{ran_, *rings_, *configs_, pdcp_};
  uint8_t ue_key_ = 0xA;
  std::map<Lcid, uint16_t> rx_sn_;
};
using ProceduresDeathTest = ProceduresTest;

TEST_F(ProceduresTest, StartsAndStopsTheCell) {
  slot_.start_error = phy::ErrorCode::InvalidConfig;
  start_cell();
  EXPECT_FALSE(slot_.cell_running());
  EXPECT_EQ(cp_.events.back().cell.error, phy::ErrorCode::InvalidConfig);
  cp_.write(cp_.command(Command::StartCell, kNoUe));
  run();
  EXPECT_TRUE(cp_.events.back().cell.running);
  EXPECT_EQ(slot_.system_info.at(0), Message{1});

  L2Command page = cp_.command(Command::Page, kNoUe);
  page.page = {.sfn = 1000, .pcch = ran_.buffer(Message{7}).release()};
  cp_.write(page);
  // An answer that was on its way when the cell stopped reaches nobody.
  const Rnti tc_rnti = ccch_request({0x10});
  cp_.write(cp_.command(Command::StopCell, kNoUe));
  respond_ccch(kNoUe, tc_rnti, true);
  run();
  EXPECT_EQ(slot_.pages.at(0).sfn, 1000);
  EXPECT_FALSE(cp_.events.back().cell.running);
  EXPECT_TRUE(slot_.ccch.empty());
  EXPECT_EQ(slot_.dropped, 1U);
}

TEST_F(ProceduresTest, RejectsAUe) {
  start_cell();
  respond_ccch(kNoUe, ccch_request({0x10}), true);
  run();
  EXPECT_TRUE(slot_.ccch.at(0).reject);
  EXPECT_EQ(slot_.ue_count(), 0U);
}

TEST_F(ProceduresTest, ConnectsSecuresAndSetsUpASession) {
  connected_with_session();
  EXPECT_EQ(up_.ue(kUe).drbs.at(1).sdap.qfi_mask, uint64_t{1} << 9);
  EXPECT_EQ(slot_.ue(kUe).prepared, kNoUeConfig);
  EXPECT_EQ(cp_.configs_back, 1U) << "the configuration of the AddUe";
  EXPECT_EQ(ngap_.open_requests(kUe), 0U);
  up_.send_dl(kUe, 1, Message{1, 2, 3});
  slot_.run();
  EXPECT_EQ(slot_.dl_sdu.at(0).pdu, (Message{1, 2, 3}));

  // NAS on SRB2 from now on (6.2)
  cp_.send(2, {0x70});
  run();
  EXPECT_EQ(slot_.dl_srb.back().bearer.lcid, 2);
}

TEST_F(ProceduresTest, ReleasesAUe) {
  connected_with_session();
  ngap_.deliver({kUe, ContextReleaseCommand{kCause}});
  const uint32_t sn = cp_.send(1, {0x80});  // RRCRelease
  run();
  slot_.acknowledge_srb(kUe, 1);
  run();
  const L2Event delivered = cp_.events.back();
  ASSERT_EQ(delivered.type, Event::SrbDelivered);
  EXPECT_EQ(delivered.srb_delivered.lcid, 1);
  EXPECT_EQ(delivered.srb_delivered.epoch, 1);
  EXPECT_EQ(delivered.srb_delivered.pdcp_sn_up_to, sn);

  const RlcSdu late{.bearer = {.ue = kUe, .lcid = 4, .epoch = 2},
                    .sdu = ran_.buffer(Message{1}).release(),
                    .pdcp_sn = 0,
                    .arrival_us = 0};
  cp_.write(cp_.command(Command::RemoveUe));
  cp_.write(cp_.up_command(UpCommand::Type::RemoveUe));
  ASSERT_TRUE(rings_->dl_sdu.try_push(late));
  run();
  cp_.srb.clear();
  ngap_.context_released(kUe, std::vector<PduSessionId>{1});
  EXPECT_EQ(slot_.ue_count() + up_.ue_count() + ngap_.ue_count(), 0U);
  EXPECT_EQ(slot_.dropped, 1U);
  // Every configuration is back.
  for (size_t i = 0; i < kUeConfigs; ++i) {
    EXPECT_NE(configs_->acquire(), kNoUeConfig);
  }
}

// 6.8.3 and 9.5: a voice flow comes and goes.
TEST_F(ProceduresTest, AddsAndRemovesAGbrFlow) {
  connected_with_session();
  SessionModify change{};
  change.id = 1;
  change.add_or_modify.push_back({.qfi = 1, .qos = {}, .arp = {}});
  ngap_.deliver({kUe, SessionModifyRequest{{change}}});
  cp_.configure(Command::ReconfigureUe, cp_.make_config({1, 2}, true, 3));
  cp_.add_drb(1, 2, 3, 1, false);
  cp_.send(1, {0x50});
  run();
  complete({0x51});
  cp_.write(cp_.command(Command::ActivateConfig));
  cp_.write(Command::ResumeBearers,
            {.lcid_mask = bit(2), .resume_mask = 0, .epoch = 3, .rnti = 0, .on_arrival = false});
  run();
  EXPECT_TRUE(slot_.ue(kUe).bearers.at(5).dl_open);
  SessionResult result{};
  result.id = 1;
  result.ok = true;
  result.flows = {1};
  ngap_.session_modify_result({kUe, {result}});

  // GFBR only: no RRC message
  cp_.configure(Command::ReconfigureUe, cp_.make_config({1, 2}, true, 3));
  cp_.write(cp_.command(Command::ActivateConfig));
  run();

  change.add_or_modify.clear();
  change.release.push_back({.qfi = 1, .cause = kCause});
  ngap_.deliver({kUe, SessionModifyRequest{{change}}});
  cp_.configure(Command::ReconfigureUe, cp_.make_config({1}, true, 3));
  cp_.send(1, {0x50});
  run();
  EXPECT_FALSE(slot_.ue(kUe).bearers.at(5).dl_open) << "the DL stops before the UE is told";
  complete({0x51});
  cp_.write(cp_.command(Command::ActivateConfig));
  UpCommand remove = cp_.up_command(UpCommand::Type::RemoveDrb, 1, 2);
  remove.epoch = 4;
  cp_.write(remove);
  cp_.write(Command::RemoveBearers,
            {.lcid_mask = bit(2), .resume_mask = 0, .epoch = 4, .rnti = 0, .on_arrival = false});
  run();
  result.flows.clear();
  ngap_.session_modify_result({kUe, {result}});
  EXPECT_EQ(slot_.ue(kUe).bearers.size(), 3U);
  EXPECT_EQ(up_.ue(kUe).drbs.size(), 1U);
  EXPECT_EQ(cp_.configs_back, 4U);
  EXPECT_EQ(ngap_.ue(kUe).sessions.at(1), std::set<Qfi>{9});
}

// 6.8.6: the COUNT of an AM DRB runs out. The new DRB has all flows of the old one, and both are
// there until the UE has changed over.
TEST_F(ProceduresTest, ReplacesADrb) {
  connected_with_session();
  cp_.configure(Command::ReconfigureUe, cp_.make_config({1, 2}, true, 3));
  cp_.add_drb(1, 2, 3, 9, true);
  cp_.send(1, {0x50});
  run();
  EXPECT_TRUE(slot_.ue(kUe).bearers.at(4).dl_open);
  EXPECT_FALSE(slot_.ue(kUe).bearers.at(5).dl_open);
  EXPECT_EQ(up_.ue(kUe).drbs.at(1).sdap.qfi_mask, up_.ue(kUe).drbs.at(2).sdap.qfi_mask);
  complete({0x51});
  cp_.write(cp_.command(Command::ActivateConfig));
  cp_.write(Command::ResumeBearers,
            {.lcid_mask = bit(2), .resume_mask = 0, .epoch = 3, .rnti = 0, .on_arrival = false});
  remove_replaced_drb(4);
  EXPECT_TRUE(slot_.ue(kUe).bearers.at(5).dl_open);
  EXPECT_EQ(up_.ue(kUe).drbs.size(), 1U);
  // The next one may follow.
  cp_.configure(Command::ReconfigureUe, cp_.make_config({2, 3}, true, 5));
  cp_.add_drb(1, 3, 5, 9, true);
  run();
  EXPECT_EQ(up_.ue(kUe).drbs.size(), 2U);
}

// 9.5, key refresh
TEST_F(ProceduresTest, RefreshesTheKey) {
  connected_with_session();
  add_flow_drb(3);
  remove_flow_drb(4);
  start_refresh(5, 0xB, kFirstRefreshRnti);
  run();
  // Nothing has changed over yet: the message and what the UE still sends have the old key.
  EXPECT_EQ(downlink().cipher, 0xA);
  EXPECT_EQ(slot_.dl_srb.back().bearer.epoch, 1);
  uplink(2, 0, true, {0x71});
  run();
  EXPECT_EQ(cp_.received.back().second, Message{0x71});
  EXPECT_EQ(up_.ue(kUe).drbs.at(1).tx_epoch, 2);
  EXPECT_TRUE(cp_.up_events.empty());

  slot_.send_c_rnti(kFirstRefreshRnti);
  ue_key_ = 0xB;
  rx_sn_ = {{1, 0}, {2, 0}};
  run();
  EXPECT_EQ(slot_.ue(kUe).c_rnti, kFirstRefreshRnti);
  EXPECT_EQ(up_.ue(kUe).drbs.at(1).tx_security.k_enc[0], 0xB);
  EXPECT_EQ(up_.ue(kUe).drbs.at(1).rx_epoch, 5);
  ASSERT_EQ(cp_.up_events.size(), 1U);
  EXPECT_EQ(cp_.up_events[0].type, UpEvent::Type::Applied);
  EXPECT_EQ(cp_.up_events[0].epoch, 5);
  // The DL stays closed until the UE has answered on the new C-RNTI (9.5, step 5).
  const size_t messages = slot_.dl_srb.size();
  cp_.send(2, {0x70});
  run();
  EXPECT_EQ(slot_.dl_srb.size(), messages);
  // The UE missed the contention resolution and comes again: no second change-over, and no loss of
  // resources before it has answered.
  const size_t events = cp_.events.size();
  slot_.send_c_rnti(kFirstRefreshRnti);
  run();
  EXPECT_EQ(cp_.events.size(), events);
  EXPECT_EQ(cp_.up_events.size(), 1U);
  complete({0x61});
  EXPECT_EQ(slot_.dl_srb.size(), messages + 1);
  EXPECT_EQ(downlink().cipher, 0xB);
  slot_.send_c_rnti(kFirstRefreshRnti);
  run();
  EXPECT_EQ(cp_.events.back().type, Event::UlResourcesLost);

  // Under the new key the identity of the removed DRB is free again (6.8.6).
  cp_.key_ = 0xB;
  add_flow_drb(6);
  EXPECT_EQ(up_.ue(kUe).drbs.size(), 2U);
}

// 6.5 and 9.5: T304 runs out, and the UE comes back with its old C-RNTI.
TEST_F(ProceduresTest, ReestablishesWhileARefreshWaits) {
  connected_with_session();
  start_refresh(3, 0xB, kLastRefreshRnti);
  run();
  const Rnti tc_rnti = ccch_request({0x11});  // RRCReestablishmentRequest
  reestablish(4, 0xC, tc_rnti);
  cp_.send(2, {0x70});  // held until SRB2 is resumed
  run();
  EXPECT_EQ(slot_.ue(kUe).c_rnti, tc_rnti);
  EXPECT_EQ(slot_.dl_srb.back().bearer.epoch, 4);
  EXPECT_EQ(downlink().message, Message{0x21});
  EXPECT_EQ(downlink().integrity, 0xC);
  EXPECT_EQ(downlink().cipher, std::nullopt);
  ASSERT_EQ(cp_.up_events.size(), 1U);
  EXPECT_EQ(cp_.up_events[0].epoch, 4) << "the refresh that never happened is closed too";
  EXPECT_TRUE(up_.ue(kUe).drbs.at(1).waiting.empty());

  complete({0x31});  // RRCReestablishmentComplete
  cp_.configure(Command::ReconfigureUe, cp_.make_config({1}, true, 4));
  cp_.send(1, {0x50});
  run();
  complete({0x51});
  cp_.write(cp_.command(Command::ActivateConfig));
  cp_.write(
      Command::ResumeBearers,
      {.lcid_mask = kSrb2 | bit(1), .resume_mask = 0, .epoch = 4, .rnti = 0, .on_arrival = false});
  run();
  EXPECT_EQ(slot_.dl_srb.back().bearer.lcid, 2);
  EXPECT_EQ(cp_.integrity_failures, 0);
}

// l2.h, RadioLinkFailure by RlcMaxRetx: only a re-establishment helps.
TEST_F(ProceduresTest, AFailedBearerWaitsForTheReestablishment) {
  connected_with_session();
  slot_.send_event(link_failure(L2Event::RlfCause::RlcMaxRetx));
  run();
  ASSERT_EQ(cp_.events.back().type, Event::RadioLinkFailure);
  EXPECT_EQ(cp_.events.back().rlf.epoch, slot_.ue(kUe).bearers.at(1).epoch);
  const size_t messages = slot_.dl_srb.size(), events = cp_.events.size();
  cp_.send(1, {0x70});
  // Commands that crossed the event are applied; they bring nothing on the air.
  cp_.configure(Command::ReconfigureUe, cp_.make_config({1}, true, 2));
  cp_.write(cp_.command(Command::ActivateConfig));
  slot_.send_c_rnti(slot_.ue(kUe).c_rnti);
  run();
  EXPECT_EQ(slot_.dl_srb.size(), messages);
  EXPECT_EQ(cp_.events.size(), events + 1) << "only the ConfigReleased";
  EXPECT_EQ(slot_.ue(kUe).bearers.size(), 3U);

  reestablish(3, 0xC, ccch_request({0x11}));
  run();
  EXPECT_EQ(slot_.dl_srb.size(), messages + 1) << "SDUs of the old epoch are gone";
  EXPECT_EQ(downlink().message, Message{0x21});
  complete({0x31});
}

// By Dtx or TimingAlignment: the UE comes back with its bearers as they were.
TEST_F(ProceduresTest, AUeThatIsHeardAgainRecovers) {
  connected_with_session();
  slot_.send_event(link_failure(L2Event::RlfCause::Dtx));
  const size_t messages = slot_.dl_srb.size();
  cp_.send(1, {0x50});
  run();
  EXPECT_EQ(slot_.dl_srb.size(), messages);
  // With an SR: the grant brings the message. What waited goes out with the old key and epoch.
  complete({0x51});
  EXPECT_EQ(cp_.events.back().type, Event::RadioLinkRecovered);
  EXPECT_EQ(slot_.dl_srb.size(), messages + 1);
  EXPECT_EQ(slot_.dl_srb.back().bearer.epoch, 1);

  // With a Msg3: the UL resources have to be set up again (2.6).
  slot_.send_event(link_failure(L2Event::RlfCause::TimingAlignment));
  slot_.send_c_rnti(slot_.ue(kUe).c_rnti);
  run();
  const size_t events = cp_.events.size();
  EXPECT_EQ(cp_.events[events - 2].type, Event::RadioLinkRecovered);
  EXPECT_EQ(cp_.events[events - 1].type, Event::UlResourcesLost);
  EXPECT_FALSE(slot_.ue(kUe).failed);
  complete({0x51});
}

// 5 s are over and RemoveUe is written, but the UE is heard again before ran-slot reads it.
TEST_F(ProceduresTest, ARecoveryThatCrossesTheRemovalIsLate) {
  connected_with_session();
  slot_.send_event(link_failure(L2Event::RlfCause::Dtx));
  run();
  cp_.write(cp_.command(Command::RemoveUe));
  cp_.write(cp_.up_command(UpCommand::Type::RemoveUe));
  slot_.send_c_rnti(slot_.ue(kUe).c_rnti);
  const size_t events = cp_.events.size();
  run();
  EXPECT_EQ(slot_.ue_count(), 0U);
  // It carries the old generation, by which RRC drops it.
  ASSERT_GT(cp_.events.size(), events);
  EXPECT_EQ(cp_.events[events].type, Event::RadioLinkRecovered);
  EXPECT_EQ(cp_.events[events].ue, kUe);
}

TEST_F(ProceduresTest, UesComeBackAfterTheCellWasStopped) {
  connected_with_session();
  cp_.write(cp_.command(Command::StopCell, kNoUe));
  run();
  EXPECT_EQ(slot_.ue(kUe).failed, L2Event::RlfCause::RlcMaxRetx);
  cp_.write(cp_.command(Command::StartCell, kNoUe));  // random access is open as before
  run();
  reestablish(3, 0xC, ccch_request({0x11}));
  run();
  EXPECT_FALSE(slot_.ue(kUe).failed);
  complete({0x31});
}

// rings.h: two rings have no order, so ran-cp empties ul_srb before it handles an event.
TEST_F(ProceduresTest, TheLastMessagesOfAUeComeBeforeItsReestablishment) {
  connected_with_session();
  const size_t before = cp_.received.size();
  uplink(1, rx_sn_[1]++, true, {0x51});
  slot_.send_ccch(Message{0x11});
  cp_.run();
  EXPECT_EQ(cp_.received_before_ccch, before + 1);
}

// The broken rules of 9.5.1 that show in the messages between the threads
TEST_F(ProceduresDeathTest, CommandsInTheWrongOrderAbort) {
  connected_with_session();
  // Re-establishment: l2_cmd before up_cmd
  EXPECT_DEATH(
      {
        cp_.write(Command::QuiesceBearers, {.lcid_mask = kSrb1 | kSrb2 | bit(1),
                                            .resume_mask = 0,
                                            .epoch = 3,
                                            .rnti = kFirstRefreshRnti,
                                            .on_arrival = true});
        cp_.reestablish_drb(1, 1, 3, 0xB);
        run();
      },
      "wrong order");
  // A new DRB: up_cmd before l2_cmd
  EXPECT_DEATH(
      {
        cp_.add_drb(1, 2, 3, 1, false);
        cp_.configure(Command::ReconfigureUe, cp_.make_config({1, 2}, true, 3));
        run();
      },
      "wrong order");
  // The end of a DRB: l2_cmd before up_cmd
  EXPECT_DEATH(
      {
        cp_.configure(Command::ReconfigureUe, cp_.make_config({}, true, 2));
        cp_.write(cp_.command(Command::ActivateConfig));
        cp_.write(
            Command::RemoveBearers,
            {.lcid_mask = bit(1), .resume_mask = 0, .epoch = 3, .rnti = 0, .on_arrival = false});
        UpCommand remove = cp_.up_command(UpCommand::Type::RemoveDrb, 1, 1);
        remove.epoch = 3;
        cp_.write(remove);
        run();
      },
      "wrong order");
  // A refresh that a DRB was not told about
  EXPECT_DEATH(
      {
        cp_.write(Command::QuiesceBearers, {.lcid_mask = kSrb1 | kSrb2 | bit(1),
                                            .resume_mask = 0,
                                            .epoch = 3,
                                            .rnti = kFirstRefreshRnti,
                                            .on_arrival = true});
        slot_.run();
        slot_.send_c_rnti(kFirstRefreshRnti);
        run();
      },
      "without ReestablishDrb");
  // Data of an epoch before its command
  EXPECT_DEATH(
      {
        (void)rings_->dl_sdu.try_push({.bearer = {.ue = kUe, .lcid = 4, .epoch = 3},
                                       .sdu = ran_.buffer(Message{1}).release(),
                                       .pdcp_sn = 0,
                                       .arrival_us = 0});
        slot_.run();
      },
      "no command has announced");
}

TEST_F(ProceduresDeathTest, WrongCommandsForBearersAbort) {
  connected_with_session();
  const auto quiesce = [&](L2Command::Bearers bearers) {
    cp_.write(Command::QuiesceBearers, bearers);
    slot_.run();
  };
  constexpr uint64_t kAll = kSrb1 | kSrb2 | bit(1);
  EXPECT_DEATH(quiesce({kSrb1 | kSrb2, 0, 3, kFirstRefreshRnti, true}), "covers all bearers");
  EXPECT_DEATH(quiesce({kAll, 0, 2, kFirstRefreshRnti, true}), "new epoch");
  EXPECT_DEATH(quiesce({kAll, 0, 3, kFirstTcRnti, true}), "range of ran-cp");
  EXPECT_DEATH(quiesce({kAll, 0, 3, 0x5555, false}), "unknown TC-RNTI");
  EXPECT_DEATH(
      {
        start_refresh(3, 0xB, kFirstRefreshRnti);
        slot_.run();
        quiesce({kAll, 0, 4, kLastRefreshRnti, true});
      },
      "waits already");
  EXPECT_DEATH(
      {
        cp_.write(Command::ResumeBearers, {bit(1), 0, 1, 0, false});
        slot_.run();
      },
      "another epoch");
  EXPECT_DEATH(
      {
        cp_.write(Command::RemoveBearers, {kSrb2, 0, 3, 0, false});
        slot_.run();
      },
      "RemoveBearers for an SRB");
  // The bearer has to leave the active configuration first, and no prepared one may bring it back.
  EXPECT_DEATH(
      {
        cp_.write(Command::RemoveBearers, {bit(1), 0, 3, 0, false});
        slot_.run();
      },
      "a configuration still has");
  EXPECT_DEATH(
      {
        cp_.configure(Command::ReconfigureUe, cp_.make_config({}, true, 2));
        cp_.write(Command::RemoveBearers, {bit(1), 0, 3, 0, false});
        slot_.run();
      },
      "a configuration still has");
  EXPECT_DEATH(
      {
        cp_.configure(Command::ReconfigureUe, cp_.make_config({}, true, 2));
        cp_.write(cp_.command(Command::ActivateConfig));
        cp_.configure(Command::ReconfigureUe, cp_.make_config({1}, true, 2));
        cp_.write(Command::RemoveBearers, {bit(1), 0, 3, 0, false});
        slot_.run();
      },
      "a configuration still has");
  EXPECT_DEATH(
      {
        cp_.write(cp_.command(Command::ActivateConfig));
        slot_.run();
      },
      "without a prepared configuration");
  // DRB 2 goes and comes back under the same key.
  add_flow_drb(3);
  remove_flow_drb(4);
  EXPECT_DEATH(
      {
        cp_.configure(Command::ReconfigureUe, cp_.make_config({1, 2}, true, 5));
        slot_.run();
      },
      "LCID is used again");
  EXPECT_DEATH(
      {
        cp_.add_drb(1, 2, 5, 1, false);
        up_.run();
      },
      "DRB identity is used again");
  cp_.key_ = 0xB;
  EXPECT_DEATH(
      {
        cp_.add_drb(1, 2, 5, 1, false);
        up_.run();
      },
      "have the same keys");
}

TEST_F(ProceduresDeathTest, WrongUesOfATestAbort) {
  EXPECT_DEATH(slot_.send_ccch(Message{1}), "random access is closed");
  connected_with_session();
  EXPECT_DEATH(
      {
        slot_.send_event(link_failure(L2Event::RlfCause::RlcMaxRetx));
        uplink(1, 0, true, {1});
      },
      "its SR gets no grant");
  EXPECT_DEATH(
      {
        slot_.send_event(link_failure(L2Event::RlfCause::TimingAlignment));
        uplink(1, 0, true, {1});
      },
      "no SR resource");
  EXPECT_DEATH(
      {
        slot_.send_event(link_failure(L2Event::RlfCause::Dtx));
        slot_.send_event(link_failure(L2Event::RlfCause::Dtx));
      },
      "failed already");
  start_refresh(3, 0xB, kFirstRefreshRnti);
  slot_.run();
  EXPECT_DEATH(slot_.send_event(link_failure(L2Event::RlfCause::Dtx)), "while a key refresh waits");
  L2Command close = cp_.command(Command::SetAdmission, kNoUe);
  close.admission = {.ra_enabled = false, .backoff_index = 0xFF};
  cp_.write(close);
  slot_.run();
  EXPECT_DEATH(slot_.send_c_rnti(kFirstRefreshRnti), "random access is closed");
}

TEST_F(ProceduresDeathTest, WrongCommandsForUesAbort) {
  EXPECT_DEATH(
      {
        cp_.write(cp_.command(Command::StartCell, kNoUe));
        slot_.run();
      },
      "without MIB and SIB1");
  start_cell();
  EXPECT_DEATH(
      {
        cp_.configure(Command::AddUe, cp_.make_config({}, false, 1), 0x4601);
        slot_.run();
      },
      "unknown TC-RNTI");
  EXPECT_DEATH(
      {
        const Rnti tc_rnti = slot_.send_ccch(Message{1});
        respond_ccch(kUe, tc_rnti, false);
        slot_.run();
      },
      "AddUe comes before");
  EXPECT_DEATH(
      {
        cp_.write(cp_.command(Command::RemoveUe));
        slot_.run();
      },
      "does not know this UE");
  connect();
  EXPECT_DEATH(
      {
        const Rnti tc_rnti = slot_.send_ccch(Message{1});
        cp_.configure(Command::AddUe, cp_.make_config({}, false, 1), tc_rnti);
        slot_.run();
      },
      "index is in use");
  EXPECT_DEATH(
      {
        const uint16_t config = cp_.make_config({}, false, 1);
        cp_.configure(Command::ReconfigureUe, config);
        cp_.configure(Command::ReconfigureUe, config);
        slot_.run();
      },
      "ConfigReleased has not come yet");
}

// 10.3: four configurations of a UE may be on the way at most.
TEST_F(ProceduresDeathTest, AFifthConfigurationAborts) {
  connected_with_session();
  const auto reconfigure = [&] {
    cp_.configure(Command::ReconfigureUe, cp_.make_config({1}, true, 2));
  };
  for (int i = 0; i < 3; ++i) {
    reconfigure();
  }
  slot_.run();  // active, prepared, and two on their way back
  EXPECT_DEATH(
      {
        reconfigure();
        slot_.run();
      },
      "a fifth configuration");
  const size_t back = cp_.configs_back;
  cp_.run();
  EXPECT_EQ(cp_.configs_back, back + 2);
  reconfigure();
  reconfigure();
  slot_.run();
  EXPECT_DEATH(
      {
        reconfigure();
        slot_.run();
      },
      "a fifth configuration");
}

// The mode of a bearer: RLC has it from l2_cmd, PDCP from up_cmd, and it stays.
TEST_F(ProceduresDeathTest, AWrongRlcModeAborts) {
  connected_with_session();
  const auto um = [&](const std::set<DrbId>& drbs) {
    const uint16_t index = cp_.make_config(drbs, true, 3);
    LogicalChannelConfig& last = configs_->edit(index).channels[drbs.size() + 1];
    last.rlc.mode = RlcConfig::Mode::Um;
    return index;
  };
  EXPECT_DEATH(
      {
        cp_.configure(Command::ReconfigureUe, um({1, 2}));
        cp_.add_drb(1, 2, 3, 1, false);  // rlc_am
        run();
      },
      "do not agree on the RLC mode");
  EXPECT_DEATH(
      {
        cp_.configure(Command::ReconfigureUe, um({1}));
        slot_.run();
      },
      "RLC mode of a bearer cannot change");
}

// 6.8.6: only a whole DRB is replaced, and one after the other.
TEST_F(ProceduresDeathTest, AWrongReplacementOfADrbAborts) {
  connected_with_session();
  add_flow_drb(3);  // DRB 2 with the flow 1
  const auto add = [&](DrbId drb, uint16_t epoch, uint64_t qfi_mask, bool default_drb) {
    UpCommand c = cp_.up_command(UpCommand::Type::AddDrb, 1, drb);
    c.drb_config.epoch = epoch;
    c.drb_config.pdcp.sn_bits = 18;
    c.drb_config.pdcp.rlc_am = true;
    c.drb_config.pdcp.sdap_ul_header = true;
    c.drb_config.sdap = {
        .default_drb = default_drb, .ul_header = true, .dl_header = false, .qfi_mask = qfi_mask};
    c.drb_config.sec = security(cp_.key_);
    cp_.write(c);
    up_.run();
  };
  constexpr uint64_t kFlow9 = uint64_t{1} << 9;
  EXPECT_DEATH(add(3, 4, kFlow9 | 4, true), "a flow on two DRBs");
  EXPECT_DEATH(add(3, 4, kFlow9, false), "a flow on two DRBs");
  add(3, 4, kFlow9, true);
  EXPECT_DEATH(add(4, 5, kFlow9, true), "a flow on three DRBs");
  EXPECT_DEATH(
      {
        cp_.add_drb(1, 4, 5, 1, false);  // for DRB 2
        up_.run();
      },
      "before RemoveDrb of the old DRB");
  EXPECT_DEATH(
      {
        UpCommand modify = cp_.up_command(UpCommand::Type::ModifyDrb, 1, 1);
        modify.drb_config.pdcp = up_.ue(kUe).drbs.at(1).pdcp;
        modify.drb_config.sdap = up_.ue(kUe).drbs.at(1).sdap;
        cp_.write(modify);
        up_.run();
      },
      "a flow on two DRBs");
  add(5, 5, 4, false);  // another flow meanwhile
  UpCommand remove = cp_.up_command(UpCommand::Type::RemoveDrb, 1, 1);
  remove.epoch = 6;
  cp_.write(remove);
  cp_.add_drb(1, 4, 7, 1, false);
  up_.run();
  EXPECT_EQ(up_.ue(kUe).drbs.size(), 4U);
}

TEST_F(ProceduresDeathTest, WrongCommandsForRanUpAbort) {
  connected_with_session();
  const auto run_up = [&](const UpCommand& command) {
    cp_.write(command);
    up_.run();
  };
  using Type = UpCommand::Type;
  EXPECT_DEATH(run_up(cp_.up_command(Type::RemoveSession, 1)), "before RemoveDrb");
  EXPECT_DEATH(run_up(cp_.up_command(Type::RemoveSession, 2)), "unknown PDU session");
  EXPECT_DEATH(run_up(cp_.up_command(Type::ModifyDrb, 1, 7)), "unknown DRB");
  UpCommand modify = cp_.up_command(Type::ModifyDrb, 1, 1);
  modify.drb_config.pdcp = up_.ue(kUe).drbs.at(1).pdcp;
  modify.drb_config.sdap = up_.ue(kUe).drbs.at(1).sdap;
  modify.drb_config.sdap.dl_header = true;
  EXPECT_DEATH(run_up(modify), "do not agree on the SDAP headers");
  modify.drb_config.pdcp.sdap_dl_header = true;
  EXPECT_DEATH(run_up(modify), "SDAP headers cannot change");
  EXPECT_DEATH(
      {
        cp_.add_session(1);
        up_.run();
      },
      "AddSession for a known");
  EXPECT_DEATH(
      {
        cp_.add_drb(2, 3, 3, 1, true);
        up_.run();
      },
      "unknown PDU session");
  EXPECT_DEATH(
      {
        cp_.add_drb(1, 3, 3, 9, false);
        up_.run();
      },
      "a flow on two DRBs");
  EXPECT_DEATH(
      {
        cp_.add_drb(1, 3, 3, 1, true);
        up_.run();
      },
      "second default DRB");
  EXPECT_DEATH(
      {
        cp_.add_drb(1, 3, 2, 1, false);
        cp_.add_drb(1, 4, 1, 2, false);
        up_.run();
      },
      "new epoch");
  EXPECT_DEATH(
      {
        cp_.reestablish_drb(1, 1, 3, 0xB);
        cp_.reestablish_drb(1, 1, 4, 0xB);
        cp_.reestablish_drb(1, 1, 5, 0xB);
        up_.run();
      },
      "a third ReestablishDrb");
}

}  // namespace
}  // namespace gstack::ran::fakes
