#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

#include "common/metrics/metrics.h"
#include "ran/api/types.h"
#include "ran/rrc/ue/ue.h"

// Shared by the parts of Rrc.
namespace gstack::ran::rrc {

template <class... F>
struct Overloaded : F... {
  using F::operator()...;
};
template <class... F>
Overloaded(F...) -> Overloaded<F...>;

inline constexpr size_t kMaxSrbMessage = 9000;  // SDU of PDCP, TS 38.323 V17.5.0 4.3.1
// Messages to a UE that its RLC has not acknowledged. NAS waits for its turn in RRC beyond the
// first number, so that one UE that is silent cannot take the buffers of the others; the second one
// times 32 UEs is what dl_srb holds. Its last place is for the RRCRelease.
inline constexpr size_t kNasWindow = 8, kMaxSent = 16;
// What fits into a block of pkt_cp with the PDCP header and the MAC-I (9.1). Of the blocks of
// pkt_cp_large there is one for every UE.
inline constexpr size_t kSmallMessage = 2304 - 12;
inline constexpr size_t kMaxTasks = 16;  // of one UE; more is an AMF that does not wait

inline constexpr uint32_t kProcedureLimitMs = 10'000;  // with all losses of the link (6.6)
inline constexpr uint32_t kReleaseMs = 100;            // 6.4
// A new key that the UE does not take, together with kProcedureLimitMs (6.8.6)
inline constexpr uint8_t kRefreshAttempts = 3;
inline constexpr uint16_t kT304Ms = 1000;   // 6.8.6
inline constexpr uint32_t kSpareMs = 1000;  // on top of the timers of the UE (9.5, 2.12)

inline constexpr size_t kConfigsPerUe = kUeConfigs / kMaxUe;  // 10.3

// epoch counts modulo 2^16.
constexpr bool newer_epoch(uint16_t epoch, uint16_t than) noexcept {
  return static_cast<int16_t>(static_cast<uint16_t>(epoch - than)) > 0;
}
constexpr uint64_t lcid_bit(Lcid lcid) noexcept { return uint64_t{1} << lcid; }
inline constexpr uint64_t kSrb1 = lcid_bit(1), kSrb2 = lcid_bit(2);

constexpr bool is_refresh_rnti(Rnti rnti) noexcept {
  return rnti >= kFirstRefreshRnti && rnti <= kLastRefreshRnti;
}

// The state of a UE that no procedure is running for
inline UeState settled_state(const Ue& ue) {
  if (!ue.secured) return UeState::Connected;
  return ue.bearers.drbs.empty() ? UeState::Secured : UeState::Active;
}

// The UE has not answered the SecurityModeCommand. An RRCRelease waits for that, too (release()).
inline bool is_securing(const Ue& ue) {
  return ue.state == UeState::SecurityPending ||
         (ue.state == UeState::Releasing && ue.guard.running());
}

inline size_t index_of(UeKey key) { return static_cast<size_t>(key.index); }

// Those of `drbs` that `others` has not got
inline std::vector<Drb> without(const std::vector<Drb>& drbs, const Bearers& others) {
  std::vector<Drb> rest;
  for (const Drb& drb : drbs) {
    if (others.find_drb(drb.config.id) == nullptr) rest.push_back(drb);
  }
  return rest;
}

inline void count(std::string_view name, std::string_view label) {
  metrics::counter(name, label).add();
}

}  // namespace gstack::ran::rrc
