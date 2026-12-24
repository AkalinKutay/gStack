#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "core/nas/ie.h"
#include "core/security/api.h"
#include "core/udm/api.h"

namespace gstack::core::amf {

// core-network.md 2.7
struct GmmTimers {
  std::chrono::seconds t3512{50 * 60};
  std::chrono::seconds t3550{6}, t3560{6}, t3570{6};
  // Back-off after a reject with #22; each UE gets up to half of it on top. At most 40 s, because
  // the steps of TS 24.008 V17.9.0 table 10.5.172 are minutes after 62 s: too coarse to spread UEs.
  std::chrono::seconds t3346{40};

  // What the UE gets: the largest coded value that is not longer.
  nas::GprsTimer3 coded_t3512() const noexcept { return nas::GprsTimer3::at_most(t3512); }
  // Mobile reachable timer, and the implicit de-registration timer after it: 4 minutes more than
  // the T3512 of the UE (TS 24.501 V17.18.1 5.3.7).
  std::chrono::seconds reachable() const noexcept {
    return *coded_t3512().duration() + std::chrono::minutes(4);
  }
};

// The keys of core.yaml that the state machine needs (core-network.md 7.5).
struct GmmConfig {
  PlmnId plmn;
  uint8_t region_id = 1;
  uint16_t set_id = 1;
  uint8_t pointer = 0;
  std::vector<uint32_t> tracking_areas{1};
  std::vector<SNssai> slices{SNssai{}};
  std::vector<IntegrityAlg> integrity_order{IntegrityAlg::nia2, IntegrityAlg::nia1};
  std::vector<CipherAlg> ciphering_order{CipherAlg::nea2, CipherAlg::nea1, CipherAlg::nea0};
  GmmTimers timers;
  // Limits, each of them: signalling connections, registered UEs. A connection beyond is released
  // without a reject; a registration beyond gets a protected #22 after the authentication.
  // At most kMaxUes: the UPF counts sessions with 16 bits, and a phone with IMS has two.
  static constexpr uint32_t kMaxUes = 0xFFFF / 2;
  uint32_t max_ues = 1024;
};
Result<void> validate(const GmmConfig&);

// "5G:mnc<3 digits>.mcc<3 digits>.3gppnetwork.org", TS 24.501 V17.18.1 9.12.1
std::string serving_network_name(const PlmnId&);

// The first algorithms of the two lists that the UE supports, TS 33.501 V17.16.0 6.7.1.1
struct SelectedAlgorithms {
  IntegrityAlg integrity = IntegrityAlg::nia2;
  CipherAlg ciphering = CipherAlg::nea2;
  friend bool operator==(const SelectedAlgorithms&, const SelectedAlgorithms&) = default;
};
std::optional<SelectedAlgorithms> select_algorithms(const GmmConfig&,
                                                    const nas::UeSecurityCapability&);

// Allowed NSSAI of TS 24.501 V17.18.1 5.5.1.2.4: the requested slices that the subscription and
// the configuration have, else the default ones. No slice is allowed: #62.
struct SliceSelection {
  nas::Nssai<8> allowed;
  nas::RejectedNssai rejected;  // requested, but not allowed
};
SliceSelection select_slices(const std::vector<SNssai>& configured,
                             const std::vector<SubscribedNssai>& subscribed,
                             const std::optional<nas::Nssai<8>>& requested);

// Value part of the Extended rejected NSSAI IE, TS 24.501 V17.18.1 9.11.3.75: one list without
// back-off timer. `rejected` is not empty.
Bytes extended_rejected_nssai(const nas::RejectedNssai& rejected);

}  // namespace gstack::core::amf
