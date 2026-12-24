#pragma once

#include <cstddef>
#include <cstdint>

#include "common/rt/rt_path.h"
#include "common/types.h"
#include "phy/api/messages.h"
#include "ran/api/types.h"

namespace gstack::ran {

// HarqRelease entries that wait for the next UlTtiRequest, which takes 32 of them (ran-protocols.md
// 2.3). One entry for each RNTI.
class HarqReleaseQueue {
 public:
  static constexpr size_t kCapacity = 128;

  GSTACK_RT void add(Rnti rnti, uint16_t harq_mask) noexcept;
  // Moves entries to the request, oldest first. Those of an RNTI that has a PUSCH in it go before
  // all others: L1 would drop the new TB of a process if its release came in a later request.
  GSTACK_RT void fill(phy::UlTtiRequest& request) noexcept;
  // An RNTI must not be given out again before its release is sent (2.6).
  GSTACK_RT bool is_pending(Rnti rnti) const noexcept;
  GSTACK_RT void clear() noexcept { entries_.clear(); }
  size_t size() const noexcept { return entries_.size(); }

 private:
  StaticVector<phy::HarqRelease, kCapacity> entries_;
};

}  // namespace gstack::ran
