#pragma once

#include <cstdint>

namespace gstack::rt {

// What the kernel lets this process do, from its resource limits and capabilities.
struct Permissions {
  int max_fifo_priority = 0;  // RLIMIT_RTPRIO; 99 with CAP_SYS_NICE
  int min_nice = 0;           // RLIMIT_NICE or the present value; -20 with CAP_SYS_NICE
  uint64_t locked_bytes = 0;  // RLIMIT_MEMLOCK; UINT64_MAX: no limit or CAP_IPC_LOCK

  static Permissions current() noexcept;
};

}  // namespace gstack::rt
