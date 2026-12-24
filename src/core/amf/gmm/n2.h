#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include "core/nas/ie.h"
#include "core/smf/api.h"

// Boundary to amf/ngap: the UE procedures of core-network.md 1.2 without ASN.1. Clauses are those
// of TS 38.413 V17.15.0.
namespace gstack::core::amf {

using ConnectionId = Id<struct ConnectionTag, uint64_t>;  // AMF UE NGAP ID, 40 bits

// 9.3.1.2, the causes of the 5GMM procedures
namespace n2_cause {
inline constexpr NgapCause kReleaseBy5gc{0, 4};
inline constexpr NgapCause kNasNormalRelease{2, 0};
inline constexpr NgapCause kNasAuthenticationFailure{2, 1};
inline constexpr NgapCause kNasDeregister{2, 2};
inline constexpr NgapCause kNasUnspecified{2, 3};
inline constexpr NgapCause kOverload{4, 0};  // control-processing-overload
}  // namespace n2_cause

// INITIAL UE MESSAGE, 8.6.1
struct InitialUeMessage {
  std::span<uint8_t> nas;  // is deciphered in place
  nas::Tai tai;            // User Location Information
  uint8_t establishment_cause = 0;
};

// NAS PDUs are protected; empty: none.
struct SessionSetup {
  uint8_t pdu_session_id = 0;
  Bytes nas;
  N2SetupRequest request;
};
struct SessionModify {
  uint8_t pdu_session_id = 0;
  Bytes nas;
  N2ModifyRequest request;
};
struct SessionRelease {
  uint8_t pdu_session_id = 0;
  N2ReleaseCommand command;
};
struct ContextSetup {
  Key256 kgnb;
  nas::UeSecurityCapability security_capability;
  nas::Nssai<8> allowed_nssai;
  Bytes nas;
  Bytes radio_capability;  // empty: the gNB asks the UE
  std::vector<SessionSetup> sessions;
  BitRates ue_ambr;  // sent with sessions only
};
struct Paging {
  nas::STmsi ue;
  nas::TaiList areas;
  nas::DrxCycle drx = nas::DrxCycle::not_specified;
  Bytes radio_capability;  // UE Radio Capability for Paging
};

// Implemented by amf/ngap. No call leads back into the state machine before it has returned.
class N2Port {
 public:
  virtual ~N2Port() = default;
  virtual void send_nas(ConnectionId, BytesView nas) = 0;             // 8.6.2
  virtual void setup_context(ConnectionId, const ContextSetup&) = 0;  // 8.3.1
  // 8.3.4 with Security Key and UE Security Capabilities
  virtual void update_key(ConnectionId, const Key256& kgnb, const nas::UeSecurityCapability&) = 0;
  // 8.3.3. The connection is over for the state machine and what still comes for it is ignored.
  virtual void release(ConnectionId, NgapCause) = 0;
  virtual void setup_sessions(ConnectionId, BytesView nas, const std::vector<SessionSetup>&,
                              const BitRates& ue_ambr) = 0;  // 8.2.1
  virtual void release_sessions(ConnectionId, BytesView nas,
                                const std::vector<SessionRelease>&) = 0;              // 8.2.2
  virtual void modify_sessions(ConnectionId, const std::vector<SessionModify>&) = 0;  // 8.2.3
  virtual void page(const Paging&) = 0;                                               // 8.5.1
  virtual void check_radio_capability(ConnectionId, BytesView radio_capability) = 0;  // 8.14.2
};

}  // namespace gstack::core::amf
