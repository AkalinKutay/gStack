#pragma once

#include <cstdint>

#include "common/buffer/fd_notifier.h"
#include "common/metrics/metrics.h"
#include "common/rt/rt_path.h"
#include "ran/api/interfaces.h"
#include "ran/api/rings.h"
#include "ran/api/up.h"

namespace gstack::ran {

// What ran-up tells ran-cp: the producer's end of up_evt. It is also the sink of the N3 port, which
// therefore can be made before RanUp. Belongs to ran-up.
class UpEvents final : public IN3Sink {
 public:
  // ran_cp: wakes the reader of the ring
  UpEvents(UpEventRing& ring, FdNotifier& ran_cp);

  // Fills in seq. ran-cp acts on the event and it comes once, so a full ring is fatal (10.2).
  GSTACK_RT void write(UpEvent event) noexcept;
  // An event that repeats itself, some of them as often as a UE likes. It is left out while the
  // ring is more than half full: the rest is for the others.
  GSTACK_RT void offer(const UpEvent& event) noexcept;
  // Once after a number of events
  GSTACK_RT void notify() noexcept;

  GSTACK_RT void on_error_indication(UeKey ue, PduSessionId session) noexcept override;
  GSTACK_RT void on_path_failure(const IpAddress& peer) noexcept override;

 private:
  UpEventRing& ring_;
  FdNotifier& ran_cp_;
  metrics::Counter& left_out_;
  const size_t capacity_;
  uint32_t next_seq_ = 0;
  bool news_ = false;
};

}  // namespace gstack::ran
