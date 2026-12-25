#include <OCTET_STRING.h>
#include <rrc_CellGroupConfig.h>
#include <rrc_DL-CCCH-Message.h>
#include <rrc_DL-DCCH-Message.h>

#include <algorithm>
#include <stdexcept>
#include <utility>

#include "tests/ran/dci_rrc/asn1_tree.h"
#include "tests/ran/rrc_ue/network.h"
#include "tests/ran/rrc_ue/uplink.h"

namespace gstack::ran::rrc::test {
namespace {

using ran::test::Node;

const Node& at(const Node& node, std::string_view path) {
  const Node* const found = node.find(path);
  if (found == nullptr) throw std::runtime_error("no " + std::string(path));
  return *found;
}
bool has(const Node& node, std::string_view path) { return node.find(path) != nullptr; }

template <class F>
void for_each(const Node& node, std::string_view path, F&& f) {
  const Node* const list = node.find(path);
  if (list == nullptr) return;
  for (const Node& item : list->children) f(item);
}

SecurityConfig config_of(uint8_t nea, uint8_t nia, bool cipher, const HalfKey& enc,
                         const HalfKey& integrity) {
  SecurityConfig config{};
  config.nea = static_cast<NeaId>(nea);
  config.nia = static_cast<NiaId>(nia);
  config.cipher = cipher;
  config.integrity = true;
  config.k_enc = enc;
  config.k_int = integrity;
  return config;
}

}  // namespace

// --- What the UE does -------------------------------------------------------------------------

void TestUe::connect(long cause, std::optional<FiveGSTmsi> tmsi) {
  Bytes request;
  if (tmsi) {
    const uint64_t whole =
        uint64_t{tmsi->amf_set} << 38 | uint64_t{tmsi->amf_pointer} << 32 | tmsi->tmsi;
    request = setup_request(whole & ((uint64_t{1} << 39) - 1), cause);
  } else {
    request = setup_request_random(0x1234567890 + network_.now_ms, cause);
  }
  connect_with(request);
  tmsi_ = tmsi;
}

void TestUe::connect_with(const Bytes& ul_ccch) {
  reset();
  tmsi_.reset();
  tc_rnti = network_.slot.send_ccch(ul_ccch);
  network_.by_tc_rnti_[tc_rnti] = this;
}

void TestUe::answer_setup(long selected_plmn, const Bytes& first_nas) {
  ASSERT_TRUE(held && held->name == "rrcSetup") << "test: the UE holds no RRCSetup";
  const Received message = std::move(*std::exchange(held, std::nullopt));
  const Node tree = ran::test::decode_tree<rrc_DL_CCCH_Message_t>(message.octets);
  const Node& body = at(tree, "message/c1/rrcSetup");
  transaction = static_cast<uint8_t>(at(body, "rrc-TransactionIdentifier").number);
  initial_nas = first_nas;
  on_setup(at(body, "criticalExtensions/rrcSetup"), selected_plmn);
}

void TestUe::send(Lcid lcid, const Bytes& message) {
  UeSrb& srb = srbs_[lcid - 1U];
  ASSERT_TRUE(srb.pdcp) << "test: the UE has no SRB" << int{lcid};
  srb.pdcp->send(network_.buffer(message));
  RlcSdu sdu{};
  while (network_.ul_of_ues_.try_pop(sdu)) {
    BufferPtr pdu = BufferPtr::adopt(sdu.sdu);
    if (network_.lose_uplink) continue;
    if (pdu.bytes().size() <= fakes::FakeRan::kBlockBytes) {
      network_.slot.send_srb(key, lcid, pdu.bytes());
    } else {  // the fake has no block for it
      const uint16_t epoch = network_.slot.ue(key).bearers.at(lcid).epoch;
      ASSERT_TRUE(
          network_.rings->ul_srb.try_push({.bearer = {.ue = key, .lcid = lcid, .epoch = epoch},
                                           .sdu = pdu.release(),
                                           .barrier = false}));
    }
  }
}

void TestUe::send_nas(const Bytes& message) { send(srb2 ? 2 : 1, information_transfer(message)); }

void TestUe::answer() {
  ASSERT_TRUE(held) << "test: the UE holds no message";
  const Received message = std::move(*std::exchange(held, std::nullopt));
  handle(message);
}

void TestUe::reestablish(long cause) {
  held.reset();
  const uint16_t mac = short_mac_i(keys().rrc_int, network_.cell.phy.phys_cell_id,
                                   network_.cell.nr_cell_identity, c_rnti);
  suspended_ = true;
  new_srb(1);
  tc_rnti = network_.slot.send_ccch(
      reestablishment_request(c_rnti, network_.cell.phy.phys_cell_id, mac, cause));
  network_.by_tc_rnti_[tc_rnti] = this;
}

void TestUe::expire_t304() {
  ASSERT_TRUE(before_) << "test: T304 does not run";
  k_gnb = before_->k_gnb;
  c_rnti = before_->c_rnti;
  drbs = before_->drbs;
  srbs_ = std::move(before_->srbs);
  before_.reset();
  key_from_amf_ = false;
  reestablish(1);
}

void TestUe::reach_new_c_rnti() {
  ASSERT_TRUE(before_) << "test: no key refresh";
  end_refresh();
  network_.slot.send_c_rnti(c_rnti);
  send(1, reconfiguration_complete(transaction));
}

void TestUe::end_refresh() {
  before_.reset();
  if (std::exchange(key_from_amf_, false)) next_k_gnb.reset();
}

void TestUe::reset() {
  connected_ = secured = srb2 = suspended_ = false;
  drbs.clear();
  srbs_ = {};
  lcids_.clear();
  before_.reset();
  held.reset();
}

const Bytes& TestUe::last(const std::string& name) const {
  const auto it = std::find_if(received.rbegin(), received.rend(),
                               [&](const Received& message) { return message.name == name; });
  if (it == received.rend()) throw std::runtime_error("the UE got no " + name);
  return it->octets;
}

size_t TestUe::count(const std::string& name) const {
  return static_cast<size_t>(
      std::count_if(received.begin(), received.end(),
                    [&](const Received& message) { return message.name == name; }));
}

// --- Its PDCP ---------------------------------------------------------------------------------

void TestUe::Sink::on_srb_sdu(UeKey /*key*/, Lcid lcid, const BufferView& message) {
  // Handled when PDCP has returned: the answer may put an end to the entity.
  const auto bytes = message.bytes();
  ue.inbox_.emplace_back(lcid, Bytes(bytes.begin(), bytes.end()));
}
void TestUe::Sink::on_srb_integrity_failure(UeKey /*key*/, Lcid lcid) {
  ADD_FAILURE() << "the UE got a message on SRB" << int{lcid} << " that fails the integrity check";
}

void TestUe::new_srb(Lcid lcid) {
  UeSrb& srb = srbs_[lcid - 1U];
  srb.epoch = static_cast<uint16_t>(srb.epoch + 1);
  srb.received = 0;
  srb.pdcp = network_.ue_pdcp_->create({.ue = key, .lcid = lcid, .epoch = srb.epoch}, sink_);
}

void TestUe::set_security(Lcid lcid, bool cipher, bool tx, bool rx) {
  const AsKeys of = keys();
  const SecurityConfig config = config_of(nea, nia, cipher, of.rrc_enc, of.rrc_int);
  if (tx) srbs_[lcid - 1U].pdcp->set_tx_security(config);
  if (rx) srbs_[lcid - 1U].pdcp->set_rx_security(config);
}

// The MAC-I of the PDU that came last, which had no cipher
void TestUe::expect_mac(const AsKeys& of, Lcid lcid) const {
  if (nia != 2) return;
  const std::span<const uint8_t> pdu = last_pdu_;
  const std::span<const uint8_t> mac = pdu.last(4);
  const uint32_t got =
      uint32_t{mac[0]} << 24 | uint32_t{mac[1]} << 16 | uint32_t{mac[2]} << 8 | mac[3];
  EXPECT_EQ(got, nia2(of.rrc_int, srbs_[lcid - 1U].received - 1, static_cast<uint8_t>(lcid - 1), 1,
                      pdu.first(pdu.size() - 4)))
      << "MAC-I of a message that the UE checks with its new key";
}

void TestUe::on_pdu(Lcid lcid, const Bytes& pdcp_pdu) {
  if (deaf) return;
  // What follows a message with new keys cannot be read before that message is answered.
  if (held && (held->name == "securityModeCommand" || held->name == "rrcReestablishment")) return;
  UeSrb& srb = srbs_[lcid - 1U];
  if (!srb.pdcp) {
    ADD_FAILURE() << "a message on SRB" << int{lcid} << ", which the UE does not have";
    return;
  }
  last_pdu_ = pdcp_pdu;
  ++srb.received;
  srb.pdcp->on_sdu({.bearer = {.ue = key, .lcid = lcid, .epoch = srb.epoch},
                    .sdu = network_.buffer(pdcp_pdu).release(),
                    .barrier = false});
  if (acknowledges && network_.slot.knows(key)) network_.slot.acknowledge_srb(key, lcid);
  for (const auto& [from, message] : std::exchange(inbox_, {})) {
    // Whether the text went through the air as it is
    const auto at = std::search(pdcp_pdu.begin(), pdcp_pdu.end(), message.begin(), message.end());
    last_ciphered_ = at == pdcp_pdu.end();
    on_message(from, message);
  }
}

// --- RRC --------------------------------------------------------------------------------------

void TestUe::on_ccch(const fakes::FakeSlot::Ccch& message) {
  if (deaf) return;
  const Node tree = ran::test::decode_tree<rrc_DL_CCCH_Message_t>(message.message);
  const Node& c1 = at(tree, "message/c1");
  received.push_back({c1.children.at(0).name, 0, message.message, false});
  if (has(c1, "rrcReject")) {
    EXPECT_TRUE(message.reject);
    return;
  }
  EXPECT_FALSE(message.reject);
  reset();
  key = message.ue;
  c_rnti = message.tc_rnti;
  network_.audits_.erase(this);
  network_.audit(*this, "rrcSetup", message.message);
  if (mode == Answer::Held) {
    held = received.back();
    return;
  }
  handle(received.back());
}

void TestUe::on_message(Lcid lcid, const Bytes& octets) {
  Node tree = ran::test::decode_tree<rrc_DL_DCCH_Message_t>(octets);
  const std::string name = at(tree, "message/c1").children.at(0).name;
  received.push_back({name, lcid, octets, last_ciphered_});
  if (name == "rrcReconfiguration" || name == "rrcReestablishment") {
    network_.audit(*this, name, octets);
  }
  const bool wants_answer = name != "dlInformationTransfer" && name != "rrcRelease";
  if (mode == Answer::Held && wants_answer) {
    held = received.back();
    return;
  }
  handle(received.back());
}

void TestUe::handle(const Received& message) {
  const Received copy = message;  // the list grows while it is handled
  const bool srb0 = copy.lcid == 0;
  const Node tree = srb0 ? ran::test::decode_tree<rrc_DL_CCCH_Message_t>(copy.octets)
                         : ran::test::decode_tree<rrc_DL_DCCH_Message_t>(copy.octets);
  const Node& body = at(tree, "message/c1").children.at(0);
  transaction = static_cast<uint8_t>(at(body, "rrc-TransactionIdentifier").number);
  if (copy.name == "rrcSetup") {
    on_setup(at(body, "criticalExtensions/rrcSetup"), 1);
  } else if (copy.name == "securityModeCommand") {
    on_security_mode_command(at(body, "criticalExtensions/securityModeCommand"));
  } else if (copy.name == "ueCapabilityEnquiry") {
    on_capability_enquiry(at(body, "criticalExtensions/ueCapabilityEnquiry"));
  } else if (copy.name == "rrcReconfiguration") {
    on_reconfiguration(at(body, "criticalExtensions/rrcReconfiguration"));
  } else if (copy.name == "rrcReestablishment") {
    on_reestablishment(at(body, "criticalExtensions/rrcReestablishment"));
  } else if (copy.name == "dlInformationTransfer") {
    // 6.2: on SRB2 as soon as there is one
    EXPECT_EQ(copy.lcid, srb2 ? 2 : 1);
    nas.push_back(at(body, "criticalExtensions/dlInformationTransfer/dedicatedNAS-Message").octets);
  } else if (copy.name == "rrcRelease") {
    connected_ = false;
  } else {
    ADD_FAILURE() << "unexpected " << copy.name;
  }
}

// 5.3.3.4
void TestUe::on_setup(const Node& body, long selected_plmn) {
  const Node& srbs = at(body, "radioBearerConfig/srb-ToAddModList");
  EXPECT_EQ(srbs.children.size(), 1U);
  EXPECT_EQ(at(srbs, "0/srb-Identity").number, 1);
  apply_cell_group(at(body, "masterCellGroup"), false);
  EXPECT_EQ(lcids_, (std::set<Lcid>{1}));
  new_srb(1);
  connected_ = true;
  std::optional<uint16_t> part2;
  if (tmsi_) {
    part2 = static_cast<uint16_t>(
        (uint64_t{tmsi_->amf_set} << 38 | uint64_t{tmsi_->amf_pointer} << 32) >> 39);
  }
  send(1, setup_complete(transaction, initial_nas, selected_plmn, part2));
}

// 5.3.4.3
void TestUe::on_security_mode_command(const Node& body) {
  const Node& algorithms = at(body, "securityConfigSMC/securityAlgorithmConfig");
  const std::string& cipher = at(algorithms, "cipheringAlgorithm").word;
  const std::string& integrity = at(algorithms, "integrityProtAlgorithm").word;
  nea = static_cast<uint8_t>(cipher.back() - '0');
  nia = static_cast<uint8_t>(integrity.back() - '0');
  if (refuses_security) return send(1, security_mode_failure(transaction));
  expect_mac(keys(), 1);
  EXPECT_FALSE(last_ciphered_);
  set_security(1, false, true, false);
  send(1, security_mode_complete(transaction));
  set_security(1, true, true, true);
  secured = true;
}

// 5.6.1.3
void TestUe::on_capability_enquiry(const Node& body) {
  EXPECT_TRUE(secured) << "TS 33.501 6.5.3";
  EXPECT_TRUE(last_ciphered_ || nea == 0);
  EXPECT_EQ(at(body, "ue-CapabilityRAT-RequestList/0/rat-Type").word, "nr");
  const Bytes answer = capability_information(transaction, capability);
  if (segment_octets == 0) return send(1, answer);
  for (const Bytes& segment : in_segments(answer, segment_octets)) send(1, segment);
}

// 5.3.5.3
void TestUe::on_reconfiguration(const Node& body) {
  const Node* const group = body.find("nonCriticalExtension/masterCellGroup");
  const Node* const update = body.find("nonCriticalExtension/masterKeyUpdate");
  Node cell_group;
  if (group != nullptr) {
    cell_group = ran::test::decode_tree<rrc_CellGroupConfig_t>(group->octets);
  }
  const Node* const sync = cell_group.find("spCellConfig/reconfigurationWithSync");
  EXPECT_EQ(sync != nullptr, update != nullptr);
  if (sync != nullptr) {
    // 5.3.5.2: only with AS security, SRB2 and a DRB, which are not suspended
    EXPECT_TRUE(secured && srb2 && !drbs.empty() && !suspended_);
    EXPECT_EQ(at(*sync, "t304").word, "ms1000");
    before_ = Before{.k_gnb = k_gnb, .c_rnti = c_rnti, .drbs = drbs, .srbs = std::move(srbs_)};
    srbs_[0].epoch = before_->srbs[0].epoch;
    srbs_[1].epoch = before_->srbs[1].epoch;
    EXPECT_EQ(at(*update, "nextHopChainingCount").number, 0);
    const bool from_amf = at(*update, "keySetChangeIndicator").number != 0;
    EXPECT_TRUE(!from_amf || next_k_gnb.has_value());
    k_gnb = horizontal_key(from_amf && next_k_gnb ? *next_k_gnb : k_gnb,
                           network_.cell.phy.phys_cell_id, network_.cell.phy.ssb_arfcn);
    c_rnti = static_cast<Rnti>(at(*sync, "newUE-Identity").number);
    for (const Lcid lcid : {Lcid{1}, Lcid{2}}) {
      new_srb(lcid);
      set_security(lcid, true, true, true);
    }
  }
  const bool new_key = sync != nullptr || suspended_;
  if (group != nullptr) apply_cell_group(*group, new_key);
  if (const Node* const bearers = body.find("radioBearerConfig")) apply_bearers(*bearers, new_key);
  check_bearers();
  for_each(body, "nonCriticalExtension/dedicatedNAS-MessageList",
           [&](const Node& item) { nas.push_back(item.octets); });
  if (sync != nullptr) {
    if (at(*update, "keySetChangeIndicator").number != 0) key_from_amf_ = true;
    if (misses_t304) return;
    end_refresh();
    network_.slot.send_c_rnti(c_rnti);
  }
  suspended_ = false;
  send(1, reconfiguration_complete(transaction));
}

// 5.3.7.5
void TestUe::on_reestablishment(const Node& body) {
  EXPECT_TRUE(suspended_) << "the UE has not asked for it";
  EXPECT_EQ(at(body, "nextHopChainingCount").number, 0);
  k_gnb = horizontal_key(k_gnb, network_.cell.phy.phys_cell_id, network_.cell.phy.ssb_arfcn);
  c_rnti = tc_rnti;
  expect_mac(keys(), 1);
  EXPECT_FALSE(last_ciphered_);
  set_security(1, true, true, true);
  send(1, reestablishment_complete(transaction));
}

// 5.3.5.5
void TestUe::apply_cell_group(const Node& container, bool new_key) {
  const Node group = ran::test::decode_tree<rrc_CellGroupConfig_t>(container.octets);
  for_each(group, "rlc-BearerToReleaseList",
           [&](const Node& lcid) { lcids_.erase(static_cast<Lcid>(lcid.number)); });
  std::set<Lcid> reestablished;
  for_each(group, "rlc-BearerToAddModList", [&](const Node& bearer) {
    const auto lcid = static_cast<Lcid>(at(bearer, "logicalChannelIdentity").number);
    const bool is_new = lcids_.insert(lcid).second;
    EXPECT_EQ(has(bearer, "servedRadioBearer"), is_new) << "Cond LCH-SetupOnly, LCID " << int{lcid};
    EXPECT_TRUE(!is_new || (has(bearer, "rlc-Config") && has(bearer, "mac-LogicalChannelConfig")));
    if (has(bearer, "reestablishRLC") || is_new) reestablished.insert(lcid);
  });
  if (!new_key) return;
  for (const Lcid lcid : lcids_) {
    if (lcid == 1 && suspended_) continue;  // the UE has done that by itself (5.3.7.4)
    EXPECT_TRUE(reestablished.contains(lcid)) << "RLC of LCID " << int{lcid} << " goes on";
  }
}

// 5.3.5.6
void TestUe::apply_bearers(const Node& config, bool new_key) {
  for_each(config, "srb-ToAddModList", [&](const Node& srb) {
    const auto id = static_cast<Lcid>(at(srb, "srb-Identity").number);
    if (id == 2 && !srb2) {
      new_srb(2);
      set_security(2, true, true, true);
      srb2 = true;
      return;
    }
    EXPECT_TRUE(has(srb, "reestablishPDCP") && new_key);
    if (suspended_ && id == 2) {
      new_srb(2);
      set_security(2, true, true, true);
    }
  });
  for_each(config, "drb-ToReleaseList",
           [&](const Node& id) { drbs.erase(static_cast<DrbId>(id.number)); });
  for_each(config, "drb-ToAddModList", [&](const Node& item) {
    const auto id = static_cast<DrbId>(at(item, "drb-Identity").number);
    const bool is_new = !drbs.contains(id);
    const Node* const sdap = item.find("cnAssociation/sdap-Config");
    const Node* const pdcp = item.find("pdcp-Config");
    EXPECT_TRUE(!is_new || (sdap != nullptr && pdcp != nullptr)) << "Cond DRBSetup, PDCP";
    EXPECT_FALSE(is_new && has(item, "reestablishPDCP"));
    UeDrb& drb = drbs[id];
    if (is_new) {
      drb = {};
      drb.keys = keys();
    }
    if (has(item, "reestablishPDCP")) {
      EXPECT_TRUE(new_key);
      drb.keys = keys();
    }
    if (sdap != nullptr) {
      const auto session = static_cast<PduSessionId>(at(*sdap, "pdu-Session").number);
      EXPECT_TRUE(is_new || session == drb.session);
      drb.session = session;
      drb.default_drb = at(*sdap, "defaultDRB").number != 0;
      const bool header = at(*sdap, "sdap-HeaderUL").word == "present";
      EXPECT_TRUE(is_new || header == drb.ul_header) << "the SDAP header is fixed";
      drb.ul_header = header;
      EXPECT_EQ(at(*sdap, "sdap-HeaderDL").word, "absent");
      for_each(*sdap, "mappedQoS-FlowsToRelease",
               [&](const Node& qfi) { drb.flows.erase(static_cast<Qfi>(qfi.number)); });
      for_each(*sdap, "mappedQoS-FlowsToAdd", [&](const Node& qfi) {
        for (auto& [other_id, other] : drbs) {
          if (other.session == session) other.flows.erase(static_cast<Qfi>(qfi.number));
        }
        drb.flows.insert(static_cast<Qfi>(qfi.number));
      });
    }
    if (pdcp != nullptr) {
      const Node* const sn = pdcp->find("drb/pdcp-SN-SizeUL");
      EXPECT_EQ(sn != nullptr, is_new) << "Cond Setup1";
      if (sn != nullptr) drb.sn_bits = sn->word == "len18bits" ? 18 : 12;
      drb.integrity = has(*pdcp, "drb/integrityProtection");
      drb.cipher = !has(*pdcp, "cipheringDisabled");
      drb.am = has(*pdcp, "drb/statusReportRequired");
    }
  });
}

void TestUe::check_bearers() const {
  std::set<Lcid> expected{1};
  if (srb2) expected.insert(2);
  for (const auto& [id, drb] : drbs) expected.insert(drb_lcid(id));
  EXPECT_EQ(lcids_, expected) << "RLC bearers and radio bearers differ";
  EXPECT_EQ(srb2, !drbs.empty()) << "5.3.1.1: SRB2 comes and goes with the DRBs";
  EXPECT_LE(drbs.size(), size_t{kMaxDrb});
}

uint8_t Network::open_transaction(const TestUe& ue) {
  if (!ue.held || ue.held->lcid == 0) return ue.transaction;
  const Node tree = ran::test::decode_tree<rrc_DL_DCCH_Message_t>(ue.held->octets);
  return static_cast<uint8_t>(
      at(at(tree, "message/c1").children.at(0), "rrc-TransactionIdentifier").number);
}

}  // namespace gstack::ran::rrc::test
