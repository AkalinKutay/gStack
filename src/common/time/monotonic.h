#pragma once

#include <cstdint>
#include <ctime>

#include "common/rt/rt_path.h"

namespace gstack {

// CLOCK_MONOTONIC, the time axis of all threads (platform.md 4.10)
GSTACK_RT inline int64_t monotonic_ns() noexcept {
  timespec now{};
  clock_gettime(CLOCK_MONOTONIC, &now);
  return int64_t{now.tv_sec} * 1'000'000'000 + now.tv_nsec;
}

}  // namespace gstack
