#pragma once

#include <atomic>
#include <cstdint>

#include "common/rt/rt_path.h"
#include "phy/api/l1.h"
#include "phy/api/messages.h"
#include "phy/processor/control_cell.h"
#include "phy/processor/cpu_l1_rings.h"
#include "phy/processor/dl_indications.h"
#include "phy/processor/dl_transmitter.h"

namespace gstack::phy {

// The states of the cell and the only consumer of phy_ctl, in l1-dl (phy.md 6.2, 6.4). A request
// that is possible goes through all threads, l1_ctl -> l1-rx -> ul_job -> l1-ul -> l1_ack, and is
// answered when it is back. Only then the next one is taken.
class ControlChain {
 public:
  // The objects outlive this one.
  ControlChain(const L1Options& options, const L1Ports& ports, CpuL1Rings& rings,
               DlIndications& indications, DlTransmitter& transmitter) noexcept
      : options_(options),
        ports_(ports),
        rings_(rings),
        indications_(indications),
        transmitter_(transmitter) {}

  // Takes what l1_ack and phy_ctl hold. false: nothing.
  GSTACK_RT bool serve() noexcept;
  // Something is on its way through the threads.
  bool is_busy() const noexcept { return is_busy_; }

  // Stepped mode, while nothing is on its way: when serve() has brought the Step back, all threads
  // have emptied their rings.
  void pass_step() noexcept { pass({.type = L1Control::Type::Step, .context = nullptr}); }

  // Any thread; 0 before the first Config.
  uint32_t dl_budget_us() const noexcept { return dl_budget_us_.load(std::memory_order_acquire); }

 private:
  enum class State : uint8_t { Idle, Configured, Running };

  GSTACK_RT void begin(const PhyControlRequest& request) noexcept;
  GSTACK_RT void configure(const ConfigRequest& cell) noexcept;
  GSTACK_RT void start() noexcept;
  GSTACK_RT void stop() noexcept;
  GSTACK_RT void pass(const L1Control& control) noexcept;
  GSTACK_RT void finish(L1Control::Type type) noexcept;

  const L1Options options_;
  const L1Ports ports_;
  CpuL1Rings& rings_;
  DlIndications& indications_;
  DlTransmitter& transmitter_;

  CellContexts contexts_;
  const CellContext* next_cell_ = nullptr;  // of a Config on its way
  State state_ = State::Idle;
  bool is_busy_ = false;
  std::atomic<uint32_t> dl_budget_us_{0};
};

}  // namespace gstack::phy
