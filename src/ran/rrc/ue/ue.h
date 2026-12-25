#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <variant>
#include <vector>

#include "common/crypto/secret.h"
#include "ran/api/interfaces.h"
#include "ran/api/ngap.h"
#include "ran/api/types.h"
#include "ran/api/ue_config.h"
#include "ran/rrc/codec/messages.h"
#include "ran/rrc/ue/bearers.h"
#include "ran/rrc/ue/timer.h"

// What RRC keeps of a UE (ran-protocols.md 6.6).
namespace gstack::ran::rrc {

enum class UeState : uint8_t {
  SetupSent,
  Connected,          // no AS security
  SecurityPending,    // SecurityModeCommand sent
  CapabilityPending,  // UECapabilityEnquiry sent
  Secured,            // no DRB
  ReconfigPending,    // RRCReconfiguration sent
  Active,
  ReestablishWait,  // RRCReestablishment sent, or its first RRCReconfiguration is due
  Releasing         // RRCRelease sent, or it follows the key refresh under way
};

// --- What is to be done for a UE, one after the other -------------------------------------------

// Clears the key of a request; the only copy is then the one that is zeroed at the end.
template <class Key>
crypto::Key256 take_key(Key& key) {
  crypto::Key256 taken{std::span<const uint8_t, 32>(key)};
  crypto::secure_zero(key.data(), key.size());
  return taken;
}

struct NasTransfer {
  Bytes nas;
};
struct ContextSetup {
  ContextSetupRequest request;  // without the key
  crypto::Key256 k_gnb;
};
struct ContextChange {
  ContextModificationRequest request;  // without the key
  std::optional<crypto::Key256> k_gnb;
};
struct FlowRelease {  // by the gNB
  PduSessionId session;
  std::vector<QosFlowCause> flows;
};
struct SessionChange {
  SessionModifyRequest request;
  // Two messages if the old and the new DRBs are too many together (start()): what the request
  // ends, then the flows that it adds or modifies
  enum class Part : uint8_t { Whole, First, Second } part = Part::Whole;
};
struct SessionDrop {  // by the gNB
  PduSessionId session;
  NgapCause cause;
};
struct DrbReplacement {  // its COUNT comes to an end (4.5)
  DrbId drb;
};
struct KeyRefreshTask {};  // local (6.8.6)
struct Restoration {};     // of UL resources, or of everything after a re-establishment
struct LimitUpdate {};     // UE-AMBR
struct DrxChange {};  // a call becomes the only thing that the UE does, or is it no more (2.11)
using Task = std::variant<Restoration, NasTransfer, ContextSetup, ContextChange,
                          SessionSetupRequest, SessionChange, SessionReleaseCommand, FlowRelease,
                          SessionDrop, DrbReplacement, KeyRefreshTask, LimitUpdate, DrxChange>;

// --- An RRCReconfiguration that the UE has not answered -----------------------------------------

struct KeyChange {
  crypto::Key256 k_gnb;  // the new one
  Rnti old_c_rnti, c_rnti;
  uint16_t epoch;
};
struct Change {
  Reconfiguration::Occasion occasion;
  Bearers bearers;  // what the UE has afterwards
  UeL2Config l2;
  std::optional<KeyChange> key;
};
struct Procedure {
  Task task;
  std::vector<SessionResult> results;  // for the AMF once the UE has answered
  std::vector<QosFlowCause> released;  // of a FlowRelease
  std::optional<Change> change;
};

// --- The UE -------------------------------------------------------------------------------------

struct Srb {
  std::unique_ptr<ISrbPdcp> pdcp;
  uint16_t epoch = 0;
  uint16_t barrier = 0;  // the last one that has come
};
struct SentMessage {  // not acknowledged by the RLC of the UE yet
  Lcid lcid;
  uint16_t epoch;
  uint32_t sn;
  Bytes nas;     // empty: not a NAS transfer
  bool release;  // RRCRelease
  bool large;    // in a block of pkt_cp_large
};
enum class GbrSource : uint8_t { RanSlot = 1, RanUp = 2 };
struct GbrWatch {         // notification control of a GBR flow (2.4.1)
  uint8_t faults = 0;     // GbrSource, of those that report that it is not fulfilled
  bool fulfilled = true;  // what the core believes
  Timer verdict;          // runs while faults may be from before a change of the flow
};
struct PendingReestablishment {
  Rnti tc_rnti = 0;
  ReestablishmentRequest request{};
  Timer limit;
};

// The UE starts from here again if the RRCReestablishment does not reach it (9.5).
struct ReestablishmentSource {
  Rnti c_rnti;
  crypto::Key256 k_gnb;
  uint8_t transaction;  // of the answer, which has to be the same every time
};

struct Ue {
  UeKey key{};
  Rnti c_rnti = 0;
  UeState state = UeState::SetupSent;
  SetupRequest request{};
  uint8_t transaction = 0;  // of the last message that wants an answer
  uint16_t epoch = 1;       // 9.5

  bool at_ngap = false;  // from initial_ue() on
  bool release_requested = false;
  bool given_up = false;  // starts nothing any more, waits for the ContextReleaseCommand

  bool lost = false;  // RadioLinkFailure without RadioLinkRecovered (6.6)
  bool guard_paused = false;
  bool ul_lost = false;  // UlResourcesLost (2.6)

  bool secured = false;
  UeSecurityCapabilities security_capabilities{};
  SecurityAlgorithms algorithms{};
  // The active one. Its NCC is always 0: only horizontal derivation in one cell (6.5).
  crypto::Key256 k_gnb;

  std::optional<UeCapabilities> capabilities;
  Bytes segments;  // of the UECapabilityInformation
  uint8_t next_segment = 0;
  std::deque<CapabilityCheckRequest> capability_checks;

  // What the UE has confirmed
  Bearers bearers;
  UeL2Config l2{};
  bool srb2 = false;
  // DRBs that the UE may still have although the gNB has given them up. The next message releases
  // them; a UE takes no offence at one that it has not got (TS 38.331 V17.18.0 5.3.5.6.4 NOTE 1).
  std::vector<Drb> leftovers;
  // The other way round: the UE may have released DRBs that are still in bearers. The request that
  // did it is the first to be repeated.
  bool release_in_doubt = false;
  std::optional<Ambr> ue_ambr;
  uint32_t integrity_kbps_dl = 0;  // as ran-up has it
  bool at_up = false;              // ran-up knows the UE
  uint32_t used_drb_ids = 0;       // under k_gnb, bit = DrbId

  std::array<Srb, 2> srbs;  // SRB1, SRB2
  std::deque<SentMessage> sent;
  // NAS that a re-establishment has cut off, for the first message after it
  std::vector<Bytes> undelivered;
  uint64_t dl_closed = 0;  // LCIDs that wait for ResumeBearers

  std::deque<Task> tasks;
  std::optional<Procedure> procedure;
  std::optional<PendingReestablishment> reestablishment;
  std::optional<ReestablishmentSource> source;  // until the RRCReestablishmentComplete
  bool restore_due = false;                     // RRCReestablishmentComplete came
  bool limits_due = false;
  std::vector<DrbId> worn_drbs;  // CountThreshold on RLC AM
  bool refresh_due = false;
  // The request at hand has had a new key for its DRB identities. It gets no second one: if there
  // are too few of them even so, its flows fail.
  bool refreshed = false;
  // Without success; refresh_total runs from the first one on. The core uses the key that it has
  // sent, so there is no going on with the old one.
  uint8_t refresh_attempts = 0;

  // ran-up: ReestablishDrb without Applied, by DRB (9.5: two at most)
  std::map<DrbId, StaticVector<uint16_t, 2>> reestablishing;
  std::map<DrbId, GbrWatch> gbr;
  L2Event::Rate rate{0, 0};  // 0: not known

  // Configurations as ran-slot has them
  uint16_t active_config = kNoUeConfig, prepared_config = kNoUeConfig;
  // C-RNTIs of key refreshes that ran-slot gives up at the barrier of the epoch (types.h)
  std::vector<Rnti> retired_rntis;
  uint16_t retired_epoch = 0;

  Timer guard, total, lost_limit, refresh_limit, refresh_total, release_limit, idle_limit;
  uint64_t last_signalling_us = 0;
  uint64_t last_data_us = 0;  // on a DRB that is not for calls (2.11)
};

}  // namespace gstack::ran::rrc
