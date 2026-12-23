#include "common/rt/permissions.h"

#include <linux/capability.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <algorithm>
#include <array>

namespace gstack::rt {
namespace {

bool has_capability(uint32_t capability) noexcept {
  __user_cap_header_struct header{_LINUX_CAPABILITY_VERSION_3, 0};
  std::array<__user_cap_data_struct, _LINUX_CAPABILITY_U32S_3> data{};
  if (syscall(SYS_capget, &header, data.data()) != 0) {
    return false;
  }
  return (data[CAP_TO_INDEX(capability)].effective & CAP_TO_MASK(capability)) != 0;
}

rlim_t soft_limit(__rlimit_resource resource) noexcept {
  rlimit limit{};
  return getrlimit(resource, &limit) == 0 ? limit.rlim_cur : 0;
}

}  // namespace

Permissions Permissions::current() noexcept {
  Permissions p;
  if (has_capability(CAP_SYS_NICE)) {
    p.max_fifo_priority = 99;
    p.min_nice = -20;
  } else {
    p.max_fifo_priority = static_cast<int>(std::min<rlim_t>(soft_limit(RLIMIT_RTPRIO), 99));
    // The limit is stored as 20 - nice (getrlimit(2)). Below it a value can only be raised.
    p.min_nice = std::min(20 - static_cast<int>(std::min<rlim_t>(soft_limit(RLIMIT_NICE), 40)),
                          getpriority(PRIO_PROCESS, 0));
  }
  const rlim_t locked = soft_limit(RLIMIT_MEMLOCK);
  p.locked_bytes = locked == RLIM_INFINITY || has_capability(CAP_IPC_LOCK) ? UINT64_MAX : locked;
  return p;
}

}  // namespace gstack::rt
