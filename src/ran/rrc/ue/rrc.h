#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "common/buffer/pool.h"
#include "common/time/slot_clock.h"
#include "ran/api/config.h"
#include "ran/api/interfaces.h"
#include "ran/api/ngap.h"
#include "ran/api/rings.h"
#include "ran/api/ue_config.h"
#include "ran/rrc/codec/broadcast.h"
#include "ran/rrc/ue/ue.h"

// RRC of the gNB: ran-protocols.md 6 and 9.5. Clauses without a document are those of TS 38.331
// V17.18.0.
namespace gstack::ran::rrc {

struct RrcOptions {
  SiConfig si;
  IpAddress n3_address{};           // of the gNB, for the DL tunnels
  bool header_compression = false;  // ran-up has a compressor (4.6)
  bool drx = false;                 // ran-slot follows the Active Time of the UEs (2.11)
};

// The other ends. All of them outlive the Rrc.
struct RrcPorts {
  L2CommandRing& l2_cmd;
  UpCommandRing& up_cmd;
  UeConfigPool& configs;
  BufferPool& packets;        // pkt_cp
  BufferPool& large_packets;  // pkt_cp_large
  ISrbPdcpFactory& srb_pdcp;
  INgap& ngap;
  const SlotClock& clock;
};

// Runs in ran-cp. The caller
//   - calls tick() every 10 ms or more often; paging frames are 10 ms long;
//   - after its calls wakes ran-up, and ran-slot as long as the cell is stopped (10.2);
//   - empties ul_srb before it hands over an event of l2_evt (rings.h).
class Rrc final : public IRrc {
 public:
  Rrc(const CellConfig& cell, const RrcConfig& config, const RrcOptions& options,
      const RrcPorts& ports);
  Rrc(const Rrc&) = delete;
  Rrc& operator=(const Rrc&) = delete;
  ~Rrc() override = default;

  void on_ngap(const NgapToRrc& message) override;
  void on_l2(const L2Event& event) override;
  void on_ul_srb(const RlcRxSdu& sdu) override;
  void on_up(const UpEvent& event) override;
  void tick(uint64_t now_us) override;
  void set_radio(bool available) override;
  void set_admission(bool allowed) override;
  void on_srb_sdu(UeKey key, Lcid lcid, const BufferView& message) override;
  void on_srb_integrity_failure(UeKey key, Lcid lcid) override;
  bool on_srb_unprotected(UeKey key, Lcid lcid, const BufferView& message) override;
  void on_srb_stuck(UeKey key, Lcid lcid) override;

  // nullopt: there is no such UE.
  std::optional<UeState> state_of(UeKey key) const;
  size_t ue_count() const noexcept;
  // L1 has confirmed the stop, or was never started; false while a start is under way
  bool cell_stopped() const noexcept { return cell_state_ == CellState::Stopped; }

 private:
  enum class CellState : uint8_t { Stopped, Starting, Running, Stopping };
  enum class Outcome : uint8_t {
    Done,     // nothing to wait for
    Started,  // the UE has to answer
    Wait,     // not now; the task stays in front
    Refresh   // the same, and it needs a change of the key
  };

  // --- cell.cpp: the cell, admission, paging
  void update_cell();
  void on_cell_state(const L2Event::Cell& cell);
  void send_system_information();
  void update_admission();
  bool admits(std::optional<EstablishmentCause> cause);
  bool overload_rejects(std::optional<EstablishmentCause> cause);
  void page(const PagingRequest& request);
  void send_pages();
  int64_t frame_now() const;

  // --- rrc.cpp: UEs, messages to them
  Ue* find(UeKey key);
  // f may remove the UE.
  template <class F>
  void for_each_ue(F&& f) {
    for (const std::unique_ptr<Ue>& ue : ues_) {
      if (ue) f(*ue);
    }
  }
  L2Command l2_command(L2Command::Type type, UeKey key);
  void write(const L2Command& command);
  UpCommand up_command(UpCommand::Type type, UeKey key, PduSessionId session = 0, DrbId drb = 0);
  void write(UpCommand& command);  // clears it: it may carry a key
  BufferPtr buffer_of(std::span<const uint8_t> message);
  void send_ccch(Rnti tc_rnti, UeKey key, std::span<const uint8_t> message);
  bool send(Ue& ue, Lcid lcid, const Result<Bytes>& message, Bytes nas = {}, bool release = false);
  bool send_nas(Ue& ue, const Bytes& nas);
  uint8_t next_transaction(Ue& ue);
  void on_delivered(Ue& ue, const L2Event::SrbDelivery& delivered);
  void requeue_undelivered(Ue& ue);
  void push_config(Ue& ue, const UeL2Config& config);
  void activate_config(Ue& ue);
  void on_config_released(uint16_t config);
  bool can_configure(const Ue& ue, size_t configs) const;
  void on_link_failure(Ue& ue, L2Event::RlfCause cause);
  void on_link_recovered(Ue& ue);
  void tick(Ue& ue);
  void start_guard(Ue& ue);
  void end_guard(Ue& ue);
  void unexpected(const Ue& ue, std::string_view message);

  void release(Ue& ue);  // RRCRelease, then the UE goes
  void release_all();
  void finish_release(Ue& ue);
  void send_release(Ue& ue);
  void remove(Ue& ue);
  // The UE is of no more use: its requests fail, and the AMF is asked to release it.
  void give_up(Ue& ue, NgapCause cause);
  void request_release(Ue& ue, NgapCause cause);

  // --- connection.cpp: setup, security, capabilities
  void on_ul_ccch(const L2Event::UlCcchMessage& message);
  void on_setup_request(Rnti tc_rnti, const SetupRequest& request, bool fallback);
  void set_up(Rnti tc_rnti, size_t index, const SetupRequest& request);
  void handle(Ue& ue, const SetupComplete& message);
  void handle(Ue& ue, const SecurityModeComplete& message);
  void handle(Ue& ue, const SecurityModeFailure& message);
  void handle(Ue& ue, const CapabilityInformation& message);
  void handle(Ue& ue, UlMessageSegment& message);
  void handle(Ue& ue, const ReconfigurationComplete& message);
  void handle(Ue& ue, const ReestablishmentComplete& message);
  void handle(Ue& ue, const UlInformationTransfer& message);
  Outcome start(Ue& ue, ContextSetup& task);
  void security_failed(Ue& ue);
  void context_secured(Ue& ue);
  void set_srb_security(Ue& ue, Lcid lcid, bool cipher);
  void check_capabilities(Ue& ue);

  // --- requests.cpp: what is done one after the other
  void enqueue(Ue& ue, Task task);
  void run(Ue& ue);
  bool is_ready(const Ue& ue) const;
  std::optional<Task> next_task(Ue& ue);
  Outcome start(Ue& ue, Restoration& task);
  Outcome start(Ue& ue, NasTransfer& task);
  Outcome start(Ue& ue, ContextChange& task);
  Outcome start(Ue& ue, SessionSetupRequest& task);
  Outcome start(Ue& ue, SessionChange& task);
  Outcome start(Ue& ue, SessionReleaseCommand& task);
  Outcome start(Ue& ue, FlowRelease& task);
  Outcome start(Ue& ue, SessionDrop& task);
  Outcome start(Ue& ue, DrbReplacement& task);
  Outcome start(Ue& ue, KeyRefreshTask& task);
  Outcome start(Ue& ue, LimitUpdate& task);
  Outcome start(Ue& ue, DrxChange& task);
  // take: gives the task away, once it is certain that it does not have to wait.
  Outcome set_up_sessions(Ue& ue, const std::vector<SessionSetup>& sessions, std::vector<Bytes> nas,
                          const std::function<Task()>& take);
  // The answer to the AMF. failure: nullopt if the UE has done it.
  void report(Ue& ue, Procedure& procedure, const std::optional<NgapCause>& failure);
  void drop_session(Ue& ue, PduSessionId session, NgapCause cause);
  // The last session has ended. The UE cannot give up its last DRB, so the gNB does without it
  // until the connection ends (6.2).
  void hollow_out(Ue& ue);
  void end_without_drb(Ue& ue);
  BearerRules rules_of(const Ue& ue);
  bool admit_gbr(const Ue& ue, const Bearers& planned, PduSessionId session,
                 const QosFlowSetup& flow);
  void release_victims();
  uint32_t new_teid(UeKey key, PduSessionId session);

  // --- voice.cpp: what a call wants besides its bearers
  void on_gbr_report(Ue& ue, DrbId drb, GbrSource source, bool fulfilled);
  void notify_gbr(Ue& ue, const Drb& drb, GbrWatch& watch);
  // The UE is about to have `next`: the flows that change are judged anew.
  void restart_gbr_watches(Ue& ue, const Bearers& next);
  void check_gbr_watches(Ue& ue);
  void on_activity(Ue& ue, const UpEvent::Activity& activity);
  bool wants_drx(const Ue& ue, const Bearers& bearers) const;

  // --- reconfiguration.cpp
  struct Plan {
    Bearers bearers;
    std::vector<Bytes> nas;
  };
  Outcome reconfigure(Ue& ue, Procedure procedure, Plan plan);
  // Ends ue.procedure without a message: the UE sees nothing of what changes.
  void configure_directly(Ue& ue, const Bearers& next);
  void apply_directly(Ue& ue, const Bearers& next);
  UeL2Config config_for(const Ue& ue, const Bearers& next,
                        std::optional<uint16_t> srb2_epoch) const;
  Result<Bytes> encode(const Ue& ue, Reconfiguration::Occasion occasion, const Bearers& next,
                       const UeL2Config& next_l2, const std::vector<Bytes>& nas,
                       const std::optional<KeyRefresh>& refresh) const;
  void add_at_up(Ue& ue, const Bearers& next);
  // The sessions and DRBs that are in both; keep_flows: none of a DRB is taken away yet.
  void modify_at_up(Ue& ue, const Bearers& from, const Bearers& to, bool keep_flows);
  void remove_bearers(Ue& ue, const std::vector<Drb>& drbs, bool at_slot);
  void remove_sessions(Ue& ue, const Bearers& from, const Bearers& to);
  void resume_bearers(Ue& ue, const Bearers& next);
  void finish_change(Ue& ue);
  void end_procedure(Ue& ue);
  void report_second_part(Ue& ue, const SessionChange& task, std::vector<SessionResult> results,
                          NgapCause cause);
  void after_change(Ue& ue);

  // --- key_change.cpp: refresh and re-establishment (9.5)
  Outcome refresh(Ue& ue, Task task);
  bool may_reestablish_drbs(const Ue& ue) const;
  void reestablish_drbs(Ue& ue, uint16_t epoch, const crypto::Key256& k_gnb);
  void quiesce(Ue& ue, uint16_t epoch, Rnti c_rnti, bool on_arrival);
  void on_barrier(Ue& ue, Lcid lcid, uint16_t epoch);
  void check_barriers(const Ue& ue) const;
  void finish_refresh(Ue& ue);
  void end_refresh_attempts(Ue& ue);
  void void_refresh(Ue& ue);
  void take_new_key(Ue& ue, const crypto::Key256& k_gnb, uint16_t epoch);
  void on_reestablishment_request(Rnti tc_rnti, const ReestablishmentRequest& request);
  bool can_reestablish(const Ue& ue, const ReestablishmentRequest& request) const;
  void try_reestablishment(Ue& ue);
  void keep_undelivered(Ue& ue);
  void roll_back(Ue& ue, bool refused);
  void retire_rnti(Ue& ue, Rnti rnti, uint16_t epoch);
  void on_applied(Ue& ue, DrbId drb, uint16_t epoch);

  const CellConfig cell_;
  const RrcConfig config_;
  const RrcOptions options_;
  RrcPorts ports_;

  uint32_t seq_ = 0;
  uint64_t now_us_ = 0;
  bool in_pdcp_ = false;  // a UE cannot go while its PDCP calls

  // The cell
  CellState cell_state_ = CellState::Stopped;
  bool radio_ = false, admission_ = true;
  bool amf_up_ = false;      // there is an association
  bool amf_serves_ = false;  // and the AMF takes UEs
  Overload overload_{false, 0xFF, 0};
  uint32_t overload_share_ = 0;
  std::optional<L2Command::Admission> admission_sent_;
  Timer cell_retry_;
  std::map<int64_t, std::vector<FiveGSTmsi>> pages_;  // by frame, counted from SFN 0

  // UEs
  std::array<std::unique_ptr<Ue>, kMaxUe> ues_;
  std::array<uint16_t, kMaxUe> generations_{};
  // Configurations of the index that ran-slot has not returned (10.3)
  std::array<uint8_t, kMaxUe> configs_out_{};
  std::array<uint8_t, kUeConfigs> config_owner_{};
  std::map<uint16_t, std::vector<Rnti>> rntis_with_config_;  // of UEs that were removed
  std::deque<Rnti> refresh_rntis_;
  std::vector<uint16_t> teid_generations_;  // by UE index and PDU session

  struct Victim {  // makes room for a GBR flow of higher priority
    UeKey ue;
    PduSessionId session;
    Qfi qfi;
  };
  std::vector<Victim> victims_;
};

}  // namespace gstack::ran::rrc
