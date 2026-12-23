#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "common/buffer/region.h"
#include "common/result.h"
#include "common/rt/thread.h"

namespace gstack::rt {

struct CoreClassSpec {
  CpuSet cpus;
  uint32_t khz = 0;  // fixed frequency
};

struct PowerSpec {    // Jetson only (orin-nx.md 1.4)
  int nvpmodel = -1;  // -1: the plan has no power key
  uint32_t gpu_mhz = 0;
};

// configs/host/<machine>.yaml: the threads of all gStack processes on one machine and the host
// settings they rely on (platform.md 4.9). scripts/host/rt.sh reads the same file.
struct ThreadPlan {
  std::string arch;  // x86_64 | aarch64
  CpuSet isolated, housekeeping;
  CoreClassSpec p, e;  // machines with one kind of core only have p
  std::vector<ThreadSpec> threads;
  std::vector<std::vector<std::string>> share_priority;  // equal priority on one CPU on purpose
  std::string boot, preempt;  // boot: grub | extlinux; preempt: empty if the plan does not set it
  CpuSet nohz_full, rcu_nocbs, irq_affinity, pm_qos_cpus;
  uint32_t pm_qos_resume_latency_us = 0;
  uint8_t xhci_irq_cpu = 0;
  PowerSpec power;
  PageSize page_size = PageSize::k2M;
  // Set by realtime: off, where any machine can run any plan: find() returns it for a name that
  // the file does not have. Code that counts threads goes through `threads` instead.
  std::optional<ThreadSpec> fallback;

  const ThreadSpec* find(std::string_view name) const noexcept;  // nullptr: not in the plan
};

// The realtime key of the configuration (platform.md 4.7).
//   strict, relaxed: the plan is checked against the rules of platform.md 4.9 and this machine.
//   off: only the form of the file is checked; every thread runs as SCHED_OTHER, nice 0, without
//        mask and polling.
enum class Realtime : uint8_t { strict, relaxed, off };

// Decides which thread names the plan must have. none: a process without L1, such as gstack-core.
enum class L1Backend : uint8_t { none, cpu, cuda };

struct Machine {
  std::string arch;   // as uname -m
  uint32_t cpus = 0;  // online

  static Machine current();
};

Result<ThreadPlan> load_plan(const std::string& path, Realtime realtime,
                             L1Backend backend = L1Backend::none);
// The same for another machine than the one it runs on.
Result<ThreadPlan> load_plan(const std::string& path, Realtime realtime, L1Backend backend,
                             const Machine& machine);

}  // namespace gstack::rt
