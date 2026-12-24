#pragma once

#include <array>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "core/amf/gmm/config.h"
#include "core/amf/gmm/n2.h"
#include "core/amf/gmm/state.h"
#include "core/amf/gmm/timer.h"
#include "core/ausf/api.h"
#include "core/udm/api.h"

namespace gstack::core::amf {

class Gmm;
struct Connection;

inline constexpr uint8_t kMaxPduSessionId = 15;
struct PduSession {
  SmContextRef ref;
  SNssai snssai;
};

// 5GMM context of an authenticated subscriber. After a deregistration it stays with its 5G-GUTI
// and security context (TS 33.501 V17.16.0 6.8.1.1.1), so the UE can return without a new 5G AKA.
struct UeContext {
  UeContext(Gmm& owner, Supi id, TimerWheel& wheel)
      : gmm(owner), supi(std::move(id)), reachability(wheel) {}

  Gmm& gmm;
  const Supi supi;
  bool registered = false;
  Connection* connection = nullptr;  // null: CM-IDLE
  // Idle UEs: false after the mobile reachable timer; no paging then (TS 24.501 5.3.7).
  bool reachable = true;
  Timer reachability;  // mobile reachable, then implicit de-registration timer

  std::optional<NasSecurityContext> security;
  nas::UeSecurityCapability security_capability;
  std::optional<nas::Guti> guti;
  // Until the UE confirms or uses `guti`, both are valid (TS 24.501 5.5.1.2.8 a, c).
  std::optional<nas::Guti> old_guti;

  AmSubscription subscription;
  nas::TaiList tai_list;
  nas::Nssai<8> allowed_nssai;
  nas::DrxCycle drx = nas::DrxCycle::not_specified;
  Bytes mm_capability, s1_network_capability;  // as received (TS 24.501 5.5.1.2.4)
  std::optional<nas::UsageSetting> usage_setting;
  std::string imeisv;
  // By PDU session ID, from the answer of create_sm_context() on: what the gNB has not answered yet
  // counts as well when the connection ends (core-network.md 8.2).
  std::array<std::optional<PduSession>, kMaxPduSessionId + 1> sessions;
  nas::PduSessionSet session_set() const noexcept {
    nas::PduSessionSet set;
    for (uint8_t id = 1; id <= kMaxPduSessionId; ++id) {
      if (sessions[id]) {
        set.add(id);
      }
    }
    return set;
  }

  // The voice indicator lives as long as the radio capability it stands for (core-network.md 1.3).
  Bytes radio_capability, radio_capability_for_paging;
  std::optional<bool> ims_voice_supported;  // IMS Voice Support Indicator of the gNB
  bool ims_voice_granted = false;           // IMS-VoPS-3GPP of the last REGISTRATION ACCEPT
};

// Counts for as long as it lives.
class Reservation {
 public:
  explicit Reservation(size_t& count) noexcept : count_(count) { ++count_; }
  ~Reservation() { --count_; }
  Reservation(const Reservation&) = delete;
  Reservation& operator=(const Reservation&) = delete;

 private:
  size_t& count_;
};

// The registration that runs on a connection
struct Registration {
  Bytes request;          // the plain REGISTRATION REQUEST that counts (TS 24.501 4.4.6)
  bool verified = false;  // the UE has proved that it is its own; else the UE context stays
  // `request` has every element that the UE has sent. Else only the cleartext ones are known, or it
  // is not from the UE at all, and SECURITY MODE COMMAND asks for it again: RINMR.
  bool complete = false;
  std::optional<nas::Guti> used_guti;  // one of ours that the UE has
  SliceSelection slices;
  // Among the GmmConfig::max_ues registered UEs, from the check of the limit until the UE is
  // registered: others are checked while this one waits for its voice check.
  std::optional<Reservation> place;
};

// 5G AKA. Stays while the SUCI is requested in between.
struct Authentication {
  nas::UeSecurityCapability capability;  // to be replayed
  SelectedAlgorithms algorithms;
  SuciOrSupi id;
  uint8_t refused_ngksi = 0;  // bit i: value i is in use at the UE
  uint8_t ngksi = 0;
  std::optional<AuthCtxId> context;  // empty: no challenge is open
  Rand rand;
  Autn autn;
  Key128 hxres_star;
  std::optional<Auts> auts;        // of the last resynchronisation
  uint8_t failures = 0;            // AUTHENTICATION FAILURE messages
  uint8_t synch_failures = 0;      // the same with #21, one after the other
  bool challenge_refused = false;  // #20 or #26 was received
};

// A challenge that was given up before the UE answered, because the UE began another registration.
// Its answers may be on the way.
struct ReplacedChallenge {
  Rand rand;
  Key128 hxres_star;
  uint8_t answers = 1;  // still possible: one for each time that it was sent
};
inline constexpr size_t kReplacedChallenges = 4;

// The new security context between SECURITY MODE COMMAND and its answer
struct PendingSecurity {
  Supi supi;
  nas::UeSecurityCapability capability;
  NasSecurityContext context;
};

// AS security context at the gNB
enum class AccessStratum : uint8_t { none, requested, active, new_key_requested };

// What the SMF wants from the gNB for one session, with a plain DL NAS TRANSPORT or without
struct SessionRequest {
  uint8_t pdu_session_id = 0;
  Bytes n1;
  N2SmRequest n2;
};

// NAS signalling connection, one per NG connection of a UE
struct Connection {
  Connection(Gmm& owner, ConnectionId connection_id, TimerWheel& wheel)
      : gmm(owner), id(connection_id), timer(wheel) {}

  Gmm& gmm;
  const ConnectionId id;
  State state = State::deregistered;
  // The verified UE; null: it has not proved its identity, so its context stays untouched.
  UeContext* ue = nullptr;
  // Secure exchange of NAS messages is established (TS 24.501 4.4.2.5).
  bool secure = false;
  nas::Tai tai;
  uint8_t establishment_cause = 0;
  AccessStratum access_stratum = AccessStratum::none;
  uint32_t kgnb_count = 0;  // UL NAS COUNT that K_gNB is derived with (TS 33.501 6.8.1.2.2)
  // PDU session IDs that the gNB was asked to release, with the context of the SMF at that time.
  // The gNB is ready for the ID after its answer (TS 38.413 V17.15.0 8.2.2.2); until then further
  // requests are held back, and what it reports is for that context only.
  std::map<uint8_t, std::optional<SmContextRef>> releasing;
  std::vector<SessionRequest> held_back;
  // By the NAS SQN of the last 256 messages to the UE: the PDU session ID of a DL NAS TRANSPORT
  // with a message of the SMF, or 0. What the gNB returns as not delivered is ciphered.
  std::array<uint8_t, 256> session_of_sqn{};

  // The procedure that waits for the UE
  Timer timer;
  std::chrono::seconds period{0};
  uint8_t expiries = 0;
  Bytes sent;  // its plain message, for the retransmission

  std::optional<Registration> registration;
  std::optional<Authentication> authentication;
  std::vector<ReplacedChallenge> replaced_challenges;  // the last ones, oldest first
  std::optional<PendingSecurity> pending_security;
  bool refused_new_keys = false;  // the UE; no further 5G AKA on this connection for new ones
  Bytes deferred_deregistration;  // TS 24.501 5.5.1.3.8 g
  bool closed = false;
};

constexpr MmState mm_state(const UeContext& ue) noexcept {
  if (ue.connection != nullptr) {
    return mm_state(ue.connection->state);
  }
  return ue.registered ? MmState::registered : MmState::deregistered;
}

}  // namespace gstack::core::amf
