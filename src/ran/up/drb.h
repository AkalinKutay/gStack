#pragma once

#include <cstddef>
#include <cstdint>

#include "common/buffer/buffer_ptr.h"
#include "common/rt/rt_path.h"
#include "ran/api/interfaces.h"
#include "ran/up/epochs.h"
#include "ran/up/ul_per.h"
#include "ran/up/up_events.h"
#include "ran/up/uplink.h"

namespace gstack::ran::up {

// What all DRBs use.
struct DrbPorts {
  IDrbPdcpFactory& pdcp;
  ISdap& sdap;
  Uplink& uplink;
  UpEvents& events;
  const uint64_t& now_us;
};

// A DRB in ran-up: its PDCP entity with what surrounds it, and the way of the UL SDUs from PDCP
// through SDAP to the queue for N3.
class Drb final : public IDrbSink {
 public:
  struct Identity {
    UeKey ue = kNoUe;
    PduSessionId session = 0;
    DrbId drb = 0;
  };

  // false: there is no PDCP entity.
  [[nodiscard]] GSTACK_RT bool open(const DrbPorts& ports, size_t place, const Identity& id,
                                    const UpCommand::DrbConfig& config) noexcept;
  // What still waits for a missing SDU goes to N3 first (TS 38.323 V17.5.0 5.1.3).
  GSTACK_RT void close() noexcept;
  GSTACK_RT void reconfigure(const UpCommand::DrbConfig& config) noexcept;
  GSTACK_RT void reestablish(const UpCommand::Reestablish& command) noexcept;

  const Identity& identity() const noexcept { return id_; }
  const Epochs& epochs() const noexcept { return epochs_; }
  // Of the DL; every UE has a limit for it (6.7).
  bool protects_integrity() const noexcept { return integrity_; }
  uint64_t last_data_us() const noexcept { return last_data_us_; }

  const SdapConfig& sdap() const noexcept { return sdap_; }
  // The DRB that this one replaces when its RemoveDrb comes; 0: none (10.3, AddDrb)
  DrbId replaces() const noexcept { return replaces_; }
  GSTACK_RT void set_replaces(DrbId drb) noexcept { replaces_ = drb; }

  // Both have been accepted (Epochs). on_uplink() returns the number of SDUs that it has delivered.
  GSTACK_RT void on_status(const RlcStatus& status) noexcept;
  GSTACK_RT size_t on_uplink(const RlcRxSdu& sdu) noexcept;
  GSTACK_RT void on_downlink(BufferPtr sdu) noexcept;
  GSTACK_RT size_t pump(uint32_t budget_bytes) noexcept { return pdcp_.tx->pump(budget_bytes); }
  GSTACK_RT bool work_left() const noexcept { return pdcp_.tx->work_left(); }  // of that pump()
  // Returns the number of SDUs that it has delivered. pump() follows.
  GSTACK_RT size_t tick() noexcept;

  // --- IDrbSink ----------------------------------------------------------------------------------

  GSTACK_RT void on_drb_sdu(const BearerId& bearer, uint32_t count,
                            BufferPtr sdu) noexcept override;
  GSTACK_RT void on_drb_integrity_failure(const BearerId& bearer, uint32_t count) noexcept override;
  GSTACK_RT void on_count_threshold(const BearerId& bearer, uint32_t count) noexcept override;

 private:
  UpEvent event(UpEvent::Type type) const noexcept;
  void report_applied() noexcept;

  const DrbPorts* ports_ = nullptr;
  DrbPdcp pdcp_{};
  Identity id_;
  size_t place_ = 0;
  Epochs epochs_;
  bool integrity_ = false;
  size_t delivered_ = 0;  // SDUs, since the start of the call
  uint64_t last_data_us_ = 0;
  uint64_t next_failure_report_us_ = 0;
  UlPerMonitor ul_per_;
  SdapConfig sdap_{};
  DrbId replaces_ = 0;
};

}  // namespace gstack::ran::up
