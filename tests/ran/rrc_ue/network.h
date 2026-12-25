#pragma once

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "common/buffer/pool.h"
#include "common/time/slot_clock.h"
#include "ran/api/rings.h"
#include "ran/api/ue_config.h"
#include "ran/rrc/ue/rrc.h"
#include "tests/ran/dci_rrc/dci_audit.h"
#include "tests/ran/fakes/fake_ngap.h"
#include "tests/ran/fakes/fake_ran.h"
#include "tests/ran/fakes/fake_slot.h"
#include "tests/ran/fakes/fake_up.h"
#include "tests/ran/rrc_ue/reference_keys.h"

// RRC between the fakes of ran-slot, ran-up and NGAP, and UEs at the far end that follow
// TS 38.331 and answer by themselves. The PDCP of the SRBs is the real one on both sides.
namespace gstack::ran::rrc::test {

class Network;

// What a UE does with a message that wants an answer.
enum class Answer : uint8_t { AtOnce, Held };

class TestUe {
 public:
  struct UeDrb {
    PduSessionId session = 0;
    bool default_drb = false, ul_header = false, cipher = false, integrity = false, am = false;
    uint8_t sn_bits = 0;
    std::set<Qfi> flows;
    AsKeys keys{};  // since the setup or the last re-establishment of its PDCP
  };
  struct Received {
    std::string name;  // of the message, as in TS 38.331
    Lcid lcid;         // 0: SRB0
    Bytes octets;
    bool ciphered;
  };

  explicit TestUe(Network& network) : network_(network) {}
  TestUe(const TestUe&) = delete;
  TestUe& operator=(const TestUe&) = delete;

  // --- What the UE does
  void connect(long cause = 3, std::optional<FiveGSTmsi> tmsi = std::nullopt);
  void connect_with(const Bytes& ul_ccch);
  // RRCSetupComplete to the RRCSetup that it holds, with other contents than its own
  void answer_setup(long selected_plmn, const Bytes& nas);
  void send_nas(const Bytes& nas);
  void send(Lcid lcid, const Bytes& message);
  // The link is bad: the UE looks for the cell again and asks for its connection (5.3.7).
  // cause: 0 reconfigurationFailure, 1 handoverFailure, 2 otherFailure
  void reestablish(long cause = 2);
  // Answers the message that it has held.
  void answer();
  // T304 of a key refresh runs out: back to the old configuration, then as above.
  void expire_t304();
  // With misses_t304: the UE gets through to its new C-RNTI after all, and answers.
  void reach_new_c_rnti();

  // --- What reaches it
  void on_ccch(const fakes::FakeSlot::Ccch& message);
  void on_pdu(Lcid lcid, const Bytes& pdcp_pdu);

  bool connected() const { return connected_; }
  bool in_refresh() const { return before_.has_value(); }  // T304 runs
  const Bytes& last(const std::string& name) const;        // throws if there was none
  size_t count(const std::string& name) const;

  UeKey key{};  // as RRC calls it, once it is connected
  Rnti c_rnti = 0;
  Rnti tc_rnti = 0;                     // of its last message on SRB0
  KeyOctets k_gnb{};                    // what NAS gives it
  std::optional<KeyOctets> next_k_gnb;  // from a new K_AMF
  uint8_t nea = 0, nia = 0;
  Bytes capability;           // UE-NR-Capability
  size_t segment_octets = 0;  // 0: the capabilities go in one message
  Bytes initial_nas{0x7E, 0x00, 0x41};
  Answer mode = Answer::AtOnce;
  bool deaf = false;  // no message gets through
  bool refuses_security = false;
  bool misses_t304 = false;  // does not reach the new C-RNTI of a key refresh
  bool acknowledges = true;  // RLC
  bool secured = false, srb2 = false;
  std::map<DrbId, UeDrb> drbs;
  std::vector<Bytes> nas;
  std::vector<Received> received;
  std::optional<Received> held;
  uint8_t transaction = 0;  // of the last message that wants an answer

 private:
  struct UeSrb {
    std::unique_ptr<ISrbPdcp> pdcp;
    uint16_t epoch = 0;
    uint32_t received = 0;  // COUNT of the next PDU
  };
  struct Sink final : ISrbSink {
    explicit Sink(TestUe& of) : ue(of) {}
    void on_srb_sdu(UeKey key, Lcid lcid, const BufferView& message) override;
    void on_srb_integrity_failure(UeKey key, Lcid lcid) override;
    void on_srb_stuck(UeKey, Lcid) override {}  // a deaf UE, which comes back with new SRBs
    TestUe& ue;
  };
  struct Before {  // the source configuration of a reconfiguration with sync
    KeyOctets k_gnb;
    Rnti c_rnti;
    std::map<DrbId, UeDrb> drbs;
    std::array<UeSrb, 2> srbs;
  };

  void on_message(Lcid lcid, const Bytes& octets);
  void handle(const Received& message);
  void on_setup(const ran::test::Node& body, long selected_plmn);
  void on_security_mode_command(const ran::test::Node& body);
  void on_capability_enquiry(const ran::test::Node& body);
  void on_reconfiguration(const ran::test::Node& body);
  void on_reestablishment(const ran::test::Node& body);
  void apply_bearers(const ran::test::Node& config, bool new_key);
  void apply_cell_group(const ran::test::Node& container, bool new_key);
  void check_bearers() const;
  void set_security(Lcid lcid, bool cipher, bool tx, bool rx);
  AsKeys keys() const { return as_keys(k_gnb, nea, nia); }
  void new_srb(Lcid lcid);
  void expect_mac(const AsKeys& of, Lcid lcid) const;
  void end_refresh();
  void reset();

  Network& network_;
  Sink sink_{*this};
  std::array<UeSrb, 2> srbs_;
  std::set<Lcid> lcids_;
  bool connected_ = false;
  bool suspended_ = false;  // SRB2 and the DRBs, after a re-establishment
  std::optional<Before> before_;
  bool key_from_amf_ = false;                  // the refresh under way takes next_k_gnb
  std::vector<std::pair<Lcid, Bytes>> inbox_;  // from PDCP
  Bytes last_pdu_;                             // PDCP PDU as received
  bool last_ciphered_ = false;
  std::optional<FiveGSTmsi> tmsi_;
};

class Network {
 public:
  struct Options {
    uint16_t bandwidth_mhz = 20;
    uint16_t max_ue = 32;
    RrcConfig rrc{};
    RrcOptions options{};
    uint32_t blocks = 1024, large_blocks = 128;
  };
  static Options defaults();
  // other_ngap: in the place of the fake one, which then stays idle
  explicit Network(const Options& options = defaults(), INgap* other_ngap = nullptr);
  Network(const Network&) = delete;
  Network& operator=(const Network&) = delete;
  virtual ~Network();

  // --- Time
  void run();     // all threads until nobody has anything left to do
  bool run_cp();  // ran-cp alone, so that the others have not read its commands yet
  void pass(uint32_t ms);

  // --- Steps of a test
  void start();  // the AMF and the radio are there
  TestUe& add_ue();
  // Up to AS security; no session
  void secure(TestUe& ue, std::vector<SessionSetup> sessions = {}, Bytes nas = {});
  // INITIAL CONTEXT SETUP REQUEST with all algorithms
  void context_setup(TestUe& ue, std::vector<SessionSetup> sessions = {}, Bytes nas = {});
  void deliver(TestUe& ue, decltype(NgapToRrc::msg) message);
  static SessionSetup session(PduSessionId id, std::vector<QosFlowSetup> flows, Bytes nas = {});
  static QosFlowSetup flow(Qfi qfi, uint8_t five_qi);
  static QosFlowSetup voice(Qfi qfi, uint64_t bits_per_s = 40'000);
  // connect() to a session with the flow 9 of 5QI 9
  TestUe& active_ue();
  void set_up_session(TestUe& ue, PduSessionId id, std::vector<QosFlowSetup> flows);
  void fail_link(TestUe& ue, L2Event::RlfCause cause);
  void send_event(TestUe& ue, L2Event::Type type, const std::function<void(L2Event&)>& fill = {});
  void send_up_event(TestUe& ue, UpEvent::Type type, PduSessionId session, DrbId drb,
                     uint32_t value = 0);

  // Everything that RRC keeps in the three other ends agrees with what the UE has.
  testing::AssertionResult consistent(TestUe& ue) const;
  // No UE, no configuration, no buffer and no C-RNTI is left anywhere.
  testing::AssertionResult empty();
  std::optional<UeState> state(const TestUe& ue) const { return rrc->state_of(ue.key); }
  // The rrc-TransactionIdentifier of the message that the UE holds, or of its last one
  static uint8_t open_transaction(const TestUe& ue);

  std::vector<L2Command::Type> l2_commands_since(size_t place) const;
  const SlotClock& clock() const { return clock_; }

  // The pools outlive everything that holds a right to their blocks.
  fakes::FakeRan ran{4096};

 private:
  AlignedVector<std::byte> packet_memory_, large_memory_;
  std::array<AlignedVector<std::byte>, 2> ue_memory_;
  std::array<std::unique_ptr<BufferPool>, 2> ue_pools_;

 public:
  std::unique_ptr<BufferPool> packets, large_packets;
  std::unique_ptr<fakes::Rings> rings = std::make_unique<fakes::Rings>();
  std::unique_ptr<UeConfigPool> configs = std::make_unique<UeConfigPool>();
  fakes::FakeSlot slot{ran, *rings, *configs};
  fakes::FakeUp up{ran, *rings};
  fakes::FakeNgap ngap{ran};
  CellConfig cell;
  uint64_t now_ms = 0;
  bool audits = true;            // DciAudit after every message with a configuration
  bool lose_uplink = false;      // what the UEs send does not arrive
  bool up_stands_still = false;  // ran-up reads nothing
  // ran-up reads its rings only every so many rounds of the other threads. FakeUp takes all
  // commands at once and then the barriers, so it must not fall behind by several procedures.
  int up_lag = 0;

 protected:
  // For a network with other ends than the fakes: ran-up until it has nothing to do, and the N2 end
  // of ran-cp. true: something came in.
  virtual void run_up() { up.run(); }
  virtual bool run_n2() { return false; }

 private:
  friend class TestUe;
  class CheckedPdcp;

  BufferPtr buffer(std::span<const uint8_t> bytes);  // for the PDCP of a UE
  void hand_over_downlink();
  void audit(TestUe& ue, const std::string& name, const Bytes& octets);

  SlotClock clock_;
  std::unique_ptr<ISrbPdcpFactory> pdcp_, ue_pdcp_;
  std::unique_ptr<ISrbPdcpFactory> checked_pdcp_;
  DlSrbRing ul_of_ues_;  // what the PDCP of the UEs sends
  std::vector<std::unique_ptr<TestUe>> ues_;
  std::map<Rnti, TestUe*> by_tc_rnti_;
  std::map<const TestUe*, ran::test::DciAudit> audits_;
  size_t ccch_seen_ = 0, srb_seen_ = 0;
  uint32_t mib_ = 0;
  Bytes sib1_;

 public:
  std::unique_ptr<Rrc> rrc;
};

// A UE with voice over NR, ROHC and 256QAM (tests/vectors/rrc)
Bytes full_capability();
Bytes minimal_capability();

}  // namespace gstack::ran::rrc::test
