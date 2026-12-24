#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <variant>
#include <vector>

#include "ran/api/config.h"
#include "ran/api/ngap.h"
#include "ran/api/types.h"
#include "ran/api/ue_config.h"
#include "ran/api/up.h"

// What the messages of ran-protocols.md 6.3 and 6.4 say, without ASN.1. Clauses are those of
// TS 38.331 V17.18.0. transaction: rrc-TransactionIdentifier, 0-3.
namespace gstack::ran::rrc {

// NOLINTBEGIN(cppcoreguidelines-pro-type-member-init): whoever makes one fills in all of it.

// --- Uplink, SRB0 -----------------------------------------------------------------------------

struct SetupRequest {
  bool has_s_tmsi_part;                     // false: a random value
  uint64_t identity;                        // 39 bits; the low ones of the 5G-S-TMSI
  std::optional<EstablishmentCause> cause;  // nullopt: a spare value
};
struct ReestablishmentRequest {
  enum class Cause : uint8_t { ReconfigurationFailure, HandoverFailure, OtherFailure } cause;
  Rnti c_rnti;
  uint16_t phys_cell_id;
  uint16_t short_mac_i;
};
// The gNB has no RRC_INACTIVE, so it cannot find the context and answers with an RRCSetup (5.3.13).
struct ResumeRequest {
  std::optional<EstablishmentCause> cause;  // nullopt: rna-Update or a spare value
};
using UlCcchMessage = std::variant<SetupRequest, ReestablishmentRequest, ResumeRequest>;

// --- Uplink, SRB1 and SRB2 --------------------------------------------------------------------

struct SetupComplete {
  struct RegisteredAmf {
    std::optional<Plmn> plmn;  // nullopt: the selected one
    uint8_t region;
    uint16_t set;
    uint8_t pointer;
  };
  uint8_t transaction;
  uint8_t selected_plmn;  // from 1: place in plmn-IdentityInfoList of SIB1
  std::optional<RegisteredAmf> registered_amf;
  bool mapped_guami;  // the GUAMI comes from an EPS identity
  std::vector<Snssai> slices;
  std::optional<FiveGSTmsi> s_tmsi;     // as a whole
  std::optional<uint16_t> s_tmsi_high;  // the 9 bits that SetupRequest.identity lacks
  Bytes nas;
};
struct ReconfigurationComplete {
  uint8_t transaction;
};
struct ReestablishmentComplete {
  uint8_t transaction;
};
struct SecurityModeComplete {
  uint8_t transaction;
};
struct SecurityModeFailure {  // unprotected (5.3.4.3)
  uint8_t transaction;
};
struct UlInformationTransfer {
  Bytes nas;
};
struct RatCapability {
  enum class Rat : uint8_t { Nr, EutraNr, Eutra, UtraFdd } rat;  // the order of RAT-Type
  Bytes container;                                               // Nr: UE-NR-Capability
};
struct CapabilityInformation {
  uint8_t transaction;
  std::vector<RatCapability> rats;
};
// A part of a CapabilityInformation: the containers of 0, 1 ... joined are the UL-DCCH message.
struct UlMessageSegment {
  uint8_t number;  // 0-15
  bool last;
  Bytes container;
};
using UlDcchMessage = std::variant<SetupComplete, ReconfigurationComplete, ReestablishmentComplete,
                                   SecurityModeComplete, SecurityModeFailure, UlInformationTransfer,
                                   CapabilityInformation, UlMessageSegment>;

// --- Downlink ---------------------------------------------------------------------------------

struct DrbConfig {  // with the channel of the same DRB in UeL2Config
  DrbId id;
  PduSessionId session;
  PdcpConfig pdcp;
  SdapConfig sdap;
  bool cipher, integrity;  // the same in all DRBs of a session, fixed at the setup (6.7)
};
struct UeConfig {  // all that RRC configures in a UE
  const UeL2Config* l2;
  std::span<const DrbConfig> drbs;  // one for every channel with a DRB
};
struct SecurityAlgorithms {
  NeaId nea;
  NiaId nia;
};
// Change of the AS keys by a reconfiguration with sync in the same cell (6.8.6)
struct KeyRefresh {
  Rnti c_rnti;                      // newUE-Identity
  uint16_t t304_ms;                 // 1000
  bool key_set_change;              // keySetChangeIndicator: the AMF has given a new K_gNB
  uint8_t next_hop_chaining_count;  // 0
};
struct Reconfiguration {
  enum class Occasion : uint8_t {
    Regular,
    // The UE has released its SR, CSI and SRS resources (5.3.12); the message gives them back
    // (ran-protocols.md 2.6).
    UlResourcesLost,
    // The first one after RRCReestablishment. The UE has kept its bearers, not the rest of the
    // cell group (5.3.7.2, 5.3.7.3).
    AfterReestablishment,
    KeyRefresh  // with `refresh`, without `nas`
  } occasion;
  uint8_t transaction;
  // What the UE has and what it shall have. The message carries the difference.
  UeConfig current, next;
  SecurityAlgorithms security;  // of the SMC
  std::optional<KeyRefresh> refresh;
  std::vector<Bytes> nas;
};
// NOLINTEND(cppcoreguidelines-pro-type-member-init)

}  // namespace gstack::ran::rrc
