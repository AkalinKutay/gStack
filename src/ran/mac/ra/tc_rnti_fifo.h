#pragma once

#include <array>
#include <bitset>
#include <cstddef>
#include <optional>

#include "common/rt/rt_path.h"
#include "ran/api/types.h"
#include "ran/mac/harq/harq_release.h"

namespace gstack::ran {

// The RNTIs that ran-slot gives out: as TC-RNTIs, which become the C-RNTIs of UEs (ran-protocols.md
// 2.6). What comes back is given out again last. The C-RNTIs of a key refresh belong to ran-cp and
// never enter; every method may be called with one and then does nothing.
class TcRntiFifo {
 public:
  static constexpr size_t kSize = kLastTcRnti - kFirstTcRnti + 1;

  TcRntiFifo() noexcept;

  // nullopt: none is free, or L1 still has to be told that the next one is free.
  GSTACK_RT std::optional<Rnti> take(const HarqReleaseQueue& releases) noexcept;
  // In use from now on. For a TC-RNTI that has been put back already: the contention resolution of
  // its UE ended while ran-cp was on its way with the AddUe.
  GSTACK_RT void claim(Rnti rnti) noexcept;
  GSTACK_RT void put(Rnti rnti) noexcept;

  size_t n_used() const noexcept { return used_.count(); }

 private:
  static bool is_mine(Rnti rnti) noexcept { return rnti >= kFirstTcRnti && rnti <= kLastTcRnti; }

  std::array<Rnti, kSize> queue_{};
  size_t first_ = 0, n_queued_ = 0;
  std::bitset<kSize> used_, queued_;  // both: claimed out of turn, still in the queue
};

}  // namespace gstack::ran
