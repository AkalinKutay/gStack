#pragma once

#include "common/types.h"

// Limits shared by modules that do not see the messages of phy/api (phy.md 7).
namespace gstack::phy {

inline constexpr size_t kMaxCb = 16;  // code blocks of one TB
inline constexpr size_t kMaxLdpcJobs =
    32;                                  // 2 UL slots of 8 PUSCH, running and detached (phy.md 5.4)
inline constexpr size_t kMaxPlanTb = 8;  // = kMaxPusch, checked in processor/queues.h
inline constexpr size_t kMaxCarrierRb = 106;  // 40 MHz at 30 kHz (phy.md 1.2)

}  // namespace gstack::phy
