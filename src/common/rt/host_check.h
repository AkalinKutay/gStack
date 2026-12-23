#pragma once

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "common/result.h"
#include "common/rt/thread_plan.h"

namespace gstack::rt {

// A host setting of platform.md 2.8 that differs from the plan.
struct HostDeviation {
  std::string setting;  // a path below / where there is one
  std::string expected, actual;
};

// The checks of scripts/host/rt.sh check, which prints the same settings. own_threads: names of the
// threads this process starts; its limits must be enough for them. Empty: all threads of the plan.
// root replaces / in the tests.
std::vector<HostDeviation> find_deviations(const ThreadPlan& plan,
                                           std::span<const std::string_view> own_threads = {},
                                           const std::string& root = {});

// Called by main() after load_plan(). strict: any deviation is an error that lists all of them.
// relaxed: the deviations are the value, one line each, for the log; the process has to start all
// the same, so a nice value it may not use is raised to the lowest permitted one. off: nothing is
// checked.
Result<std::vector<std::string>> check_host(ThreadPlan& plan, Realtime realtime,
                                            std::span<const std::string_view> own_threads = {},
                                            const std::string& root = {});

// mlockall() for current and future pages, called before the pools and threads are created.
// strict: a failure is an error. relaxed: tried, the value is a warning for the log or empty.
// off: not called.
Result<std::string> lock_memory(Realtime realtime);

}  // namespace gstack::rt
