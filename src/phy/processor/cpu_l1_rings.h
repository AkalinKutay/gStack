#pragma once

#include <cstdint>

#include "common/buffer/notifier.h"
#include "phy/processor/queues.h"

namespace gstack::phy {

// The rings between the threads of CpuL1 and the Notifier of each thread (phy.md 6.1). They outlive
// the threads.
struct CpuL1Rings {
  struct SpinUs {  // of the thread plan
    uint32_t dl, rx, ul;
  };
  explicit CpuL1Rings(const SpinUs& spin) noexcept : dl(spin.dl), rx(spin.rx), ul(spin.ul) {}

  L1StepRing l1_step;
  L1CtlRing l1_ctl;
  UlJobRing ul_job;
  GridFreeRing grid_free;
  L1AckRing l1_ack;

  Notifier dl;  // l1-dl: phy_ctl, phy_dl, l1_ack, l1_step
  Notifier rx;  // l1-rx: phy_ul, rx_chunk, l1_ctl
  Notifier ul;  // l1-ul: ul_job and the end of LDPC jobs
};

}  // namespace gstack::phy
