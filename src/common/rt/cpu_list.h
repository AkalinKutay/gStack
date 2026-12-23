#pragma once

#include <optional>
#include <string>
#include <string_view>

#include "common/rt/thread.h"

namespace gstack::rt {

// The kernel's list format, "0-7,10-11"; an empty set is "".
std::string format_cpu_list(const CpuSet& cpus);
std::optional<CpuSet> parse_cpu_list(std::string_view text);  // nullopt: not a list of CPUs < 64

}  // namespace gstack::rt
