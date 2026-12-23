#include "common/rt/thread_plan.h"

#include <sys/utsname.h>
#include <unistd.h>

#include <algorithm>
#include <cstddef>
#include <initializer_list>
#include <map>
#include <utility>

#include "common/config/config.h"
#include "common/rt/cpu_list.h"
#include "common/rt/permissions.h"

namespace gstack::rt {
namespace {

constexpr std::string_view kWorkerPrefix = "l1-worker/";
constexpr size_t kMaxNameLength = 15;
constexpr uint32_t kMaxSpinUs = 5;

// The nodes stay with the values, so that a broken rule is reported with its line.
struct PlanFile {
  explicit PlanFile(ConfigNode node) : root(std::move(node)) {}

  ConfigNode root;
  ThreadPlan plan;
  std::vector<ConfigNode> thread_nodes;  // parallel to plan.threads
  std::vector<ConfigNode> group_nodes;   // parallel to plan.share_priority
};

void bind_cpus(ConfigNode node, CpuSet& out, bool required) {
  const std::vector<ConfigNode> items = node.items();
  if (items.empty() && required) {
    node.fail("at least one CPU is required");
  }
  for (ConfigNode item : items) {
    uint32_t cpu = 0;
    item.value(cpu, {0, static_cast<uint32_t>(out.size() - 1)});
    out.set(cpu);
  }
}

// ConfigNode::choice() keeps the default if the key is missing; these keys have none.
void bind_word(ConfigNode& node, std::string_view key, std::string& out,
               std::initializer_list<std::string_view> words, bool required = true) {
  const std::string unset(1, '\0');
  std::string text = unset;
  if (required) {
    node.required(key, text);
  } else {
    node.optional(key, text);
  }
  if (text == unset) {
    return;  // missing or, already reported, not a word
  }
  if (std::find(words.begin(), words.end(), text) == words.end()) {
    std::string names;
    for (const std::string_view word : words) {
      names.append(names.empty() ? "" : ", ").append(word);
    }
    node.child(key).fail("expected one of: " + names + "; got '" + text + "'");
    return;
  }
  out = text;
}

void bind_core_class(ConfigNode node, CoreClassSpec& out, bool required) {
  bind_cpus(node.child("cpus"), out.cpus, required);
  node.optional("freq_khz", out.khz, {100'000, 10'000'000});
  if ((required || out.cpus.any()) && out.khz == 0) {
    node.child("freq_khz").fail("required key is missing");
  } else if (out.cpus.none() && out.khz != 0) {
    node.child("cpus").fail("required key is missing");
  }
}

void bind_thread(ConfigNode& node, ThreadSpec& out) {
  node.required("name", out.name);
  bind_cpus(node.child("cpus"), out.cpus, true);
  node.choice("policy", out.policy, {{"other", SchedPolicy::other}, {"fifo", SchedPolicy::fifo}});
  node.optional("priority", out.priority, {0, 99});
  node.optional("nice", out.nice, {-20, 19});
  node.optional("stack_kib", out.stack_kib, {64, 65'536});
  node.optional("spin_us", out.spin_us);
  node.optional("external", out.external);
}

void bind(PlanFile& file) {
  ConfigNode& root = file.root;
  ThreadPlan& plan = file.plan;
  bind_word(root, "arch", plan.arch, {"x86_64", "aarch64"});
  std::string page_size;
  bind_word(root, "page_size", page_size, {"4k", "2m"});
  plan.page_size = page_size == "4k" ? PageSize::k4K : PageSize::k2M;

  ConfigNode cpus = root.child("cpus");
  bind_cpus(cpus.child("isolated"), plan.isolated, true);
  bind_cpus(cpus.child("housekeeping"), plan.housekeeping, true);
  bind_core_class(cpus.child("p"), plan.p, true);
  bind_core_class(cpus.child("e"), plan.e, false);

  ConfigNode kernel = root.child("kernel");
  bind_word(kernel, "boot", plan.boot, {"grub", "extlinux"});
  bind_cpus(kernel.child("nohz_full"), plan.nohz_full, false);
  bind_cpus(kernel.child("rcu_nocbs"), plan.rcu_nocbs, false);
  bind_cpus(kernel.child("irq_affinity"), plan.irq_affinity, true);
  bind_word(kernel, "preempt", plan.preempt, {"none", "voluntary", "full"}, false);

  ConfigNode cstate = root.child("cstate");
  bind_cpus(cstate.child("cpus"), plan.pm_qos_cpus, true);
  // 0 means "no limit" to the kernel (ABI/testing/sysfs-devices-power).
  cstate.required("pm_qos_resume_latency_us", plan.pm_qos_resume_latency_us, {1, 1'000'000});
  root.child("irq").required("xhci_cpu", plan.xhci_irq_cpu, {0, 63});

  ConfigNode power = root.child("power");
  power.optional("nvpmodel", plan.power.nvpmodel, {0, 255});
  power.optional("gpu_mhz", plan.power.gpu_mhz, {1, 10'000});
  if ((plan.power.nvpmodel >= 0) != (plan.power.gpu_mhz != 0)) {
    power.fail("nvpmodel and gpu_mhz belong together");
  }

  for (ConfigNode& node : root.child("threads").items()) {
    bind_thread(node, plan.threads.emplace_back());
    file.thread_nodes.push_back(node);
  }
  for (ConfigNode& node : root.child("share_priority").items()) {
    std::vector<std::string>& group = plan.share_priority.emplace_back();
    for (ConfigNode item : node.items()) {
      item.value(group.emplace_back());
    }
    file.group_nodes.push_back(node);
  }
}

std::string quoted(std::string_view name) { return "'" + std::string(name) + "'"; }

// The rules of platform.md 4.9, on a file whose form is valid.
class RuleCheck {
 public:
  RuleCheck(PlanFile& file, L1Backend backend, const Machine& machine)
      : root_(file.root), plan_(file.plan), file_(file), backend_(backend), machine_(machine) {}

  void run() {
    machine();
    cpu_sets();
    names();
    placement();
    shared_priorities();
    equal_priorities();
  }

 private:
  void machine() {
    if (plan_.arch != machine_.arch) {
      root_.child("arch").fail("this machine is " + machine_.arch);
    }
    if ((plan_.p.cpus & plan_.e.cpus).any()) {
      root_.child("cpus").fail("p and e must not share a CPU");
    }
    CpuSet all;
    for (size_t cpu = 0; cpu < std::min<size_t>(machine_.cpus, all.size()); ++cpu) {
      all.set(cpu);
    }
    if ((plan_.p.cpus | plan_.e.cpus) != all || machine_.cpus > all.size()) {
      root_.child("cpus").fail("p and e cover CPUs " +
                               format_cpu_list(plan_.p.cpus | plan_.e.cpus) +
                               ", but this machine has " + std::to_string(machine_.cpus));
    }
    if (plan_.power.nvpmodel >= 0 && plan_.arch == "x86_64") {
      root_.child("power").fail("only Jetson has power modes");
    }
  }

  // Every other CPU of the file must be one of the p and e CPUs.
  void cpu_sets() {
    ConfigNode cpus = root_.child("cpus"), kernel = root_.child("kernel");
    known(cpus.child("isolated"), plan_.isolated);
    known(cpus.child("housekeeping"), plan_.housekeeping);
    known(kernel.child("nohz_full"), plan_.nohz_full);
    known(kernel.child("rcu_nocbs"), plan_.rcu_nocbs);
    known(kernel.child("irq_affinity"), plan_.irq_affinity);
    known(root_.child("cstate").child("cpus"), plan_.pm_qos_cpus);
    known(root_.child("irq").child("xhci_cpu"), CpuSet().set(plan_.xhci_irq_cpu));
    for (size_t i = 0; i < plan_.threads.size(); ++i) {
      known(file_.thread_nodes[i].child("cpus"), plan_.threads[i].cpus);
    }
    if ((plan_.isolated & plan_.housekeeping).any()) {
      cpus.child("housekeeping")
          .fail("CPUs " + format_cpu_list(plan_.isolated & plan_.housekeeping) +
                " are isolated as well");
    }
  }

  void known(ConfigNode node, const CpuSet& cpus) {
    const CpuSet unknown = cpus & ~(plan_.p.cpus | plan_.e.cpus);
    if (unknown.any()) {
      node.fail("CPUs " + format_cpu_list(unknown) + " are not in cpus.p or cpus.e");
    }
  }

  void names() {
    for (size_t i = 0; i < plan_.threads.size(); ++i) {
      const std::string& name = plan_.threads[i].name;
      if (name.empty() || name.size() > kMaxNameLength) {
        file_.thread_nodes[i].child("name").fail("a name has 1 to 15 characters");
      }
      if (plan_.find(name) != &plan_.threads[i]) {
        file_.thread_nodes[i].child("name").fail("the name " + quoted(name) + " is used twice");
      }
    }
    const auto own = std::count_if(plan_.threads.begin(), plan_.threads.end(),
                                   [](const ThreadSpec& t) { return !t.external; });
    if (static_cast<size_t>(own) > kMaxThreads - 1) {
      root_.child("threads").fail("more than " + std::to_string(kMaxThreads - 1) + " threads");
    }

    std::vector<std::string> required{"usb-evt", "radio-evt", "radio-rx", "radio-tx", "ran-slot",
                                      "l1-dl",   "l1-ul",     "ran-up",   "core-upf", "uhd-log",
                                      "ran-cp",  "core-ctrl", "log",      "metrics",  "trace"};
    if (backend_ == L1Backend::cpu) {
      required.emplace_back("l1-rx");
      // At least one worker, numbered without a gap.
      const auto workers =
          std::count_if(plan_.threads.begin(), plan_.threads.end(),
                        [](const ThreadSpec& t) { return t.name.starts_with(kWorkerPrefix); });
      for (std::ptrdiff_t i = 0; i < std::max<std::ptrdiff_t>(workers, 1); ++i) {
        required.push_back(std::string(kWorkerPrefix) + std::to_string(i));
      }
    }
    std::string missing;
    for (const std::string& name : required) {
      if (plan_.find(name) == nullptr) {
        missing.append(missing.empty() ? "" : ", ").append(name);
      }
    }
    if (!missing.empty()) {
      root_.child("threads").fail("missing: " + missing);
    }
  }

  void placement() {
    for (size_t i = 0; i < plan_.threads.size(); ++i) {
      const ThreadSpec& t = plan_.threads[i];
      ConfigNode& node = file_.thread_nodes[i];
      if (t.policy == SchedPolicy::fifo) {
        if (t.priority == 0) {
          node.fail(quoted(t.name) + ": a fifo thread needs a priority from 1 to 99");
        }
        if (t.nice != 0) {
          node.child("nice").fail("only for policy: other");
        }
        if (t.cpus.count() != 1) {
          node.child("cpus").fail("a fifo thread runs on exactly one CPU");
        } else if ((t.cpus & plan_.isolated).none() && t.name != "core-upf" &&
                   t.name != "uhd-log") {
          node.child("cpus").fail("a fifo thread runs on an isolated CPU");
        }
      } else {
        if (t.priority != 0) {
          node.child("priority").fail("only for policy: fifo");
        }
        if ((t.cpus & ~plan_.housekeeping).any()) {
          node.child("cpus").fail("a thread with policy: other runs on housekeeping CPUs only");
        }
      }
      if (t.spin_us > kMaxSpinUs) {
        node.child("spin_us").fail("at most " + std::to_string(kMaxSpinUs));
      }
    }
  }

  void shared_priorities() {
    for (size_t g = 0; g < plan_.share_priority.size(); ++g) {
      const std::vector<std::string>& group = plan_.share_priority[g];
      ConfigNode& node = file_.group_nodes[g];
      if (group.size() < 2) {
        node.fail("a group has at least two threads");
        continue;
      }
      const ThreadSpec* first = plan_.find(group.front());
      for (const std::string& name : group) {
        const ThreadSpec* t = plan_.find(name);
        if (t == nullptr) {
          node.fail("no thread is named " + quoted(name));
        } else if (t->policy != SchedPolicy::fifo || t->spin_us != 0) {
          node.fail(quoted(name) + " must have policy: fifo and spin_us: 0");
        } else if (first != nullptr && (t->cpus != first->cpus || t->priority != first->priority)) {
          node.fail(quoted(name) + " and " + quoted(first->name) +
                    " must have the same CPU and priority");
        }
        if (!group_of_.emplace(name, g).second) {
          node.fail(quoted(name) + " is listed twice");
        }
      }
    }
  }

  void equal_priorities() {
    for (size_t i = 0; i < plan_.threads.size(); ++i) {
      const ThreadSpec& a = plan_.threads[i];
      for (size_t j = 0; j < i && a.policy == SchedPolicy::fifo; ++j) {
        const ThreadSpec& b = plan_.threads[j];
        const auto group_a = group_of_.find(a.name), group_b = group_of_.find(b.name);
        const bool grouped = group_a != group_of_.end() && group_b != group_of_.end() &&
                             group_a->second == group_b->second;
        if (b.policy == SchedPolicy::fifo && a.priority == b.priority && (a.cpus & b.cpus).any() &&
            !grouped) {
          file_.thread_nodes[i]
              .child("priority")
              .fail("the same as " + quoted(b.name) + " on CPU " +
                    format_cpu_list(a.cpus & b.cpus) + "; only a share_priority group may do that");
        }
      }
    }
  }

  ConfigNode& root_;
  ThreadPlan& plan_;
  PlanFile& file_;
  L1Backend backend_;
  const Machine& machine_;
  std::map<std::string, size_t> group_of_;
};

// realtime: off. The defaults of ThreadSpec, except what does not touch the scheduler. In a process
// that was itself started with a nice value, 0 may be out of reach.
ThreadSpec without_realtime(const ThreadSpec& t) {
  ThreadSpec plain;
  plain.name = t.name;
  plain.nice = std::max(0, Permissions::current().min_nice);
  plain.stack_kib = t.stack_kib;
  plain.spin_us = 0;
  plain.external = t.external;
  return plain;
}

}  // namespace

const ThreadSpec* ThreadPlan::find(std::string_view name) const noexcept {
  for (const ThreadSpec& thread : threads) {
    if (thread.name == name) {
      return &thread;
    }
  }
  return fallback ? &*fallback : nullptr;
}

Machine Machine::current() {
  utsname name{};
  uname(&name);
  return {name.machine, static_cast<uint32_t>(sysconf(_SC_NPROCESSORS_ONLN))};
}

Result<ThreadPlan> load_plan(const std::string& path, Realtime realtime, L1Backend backend) {
  return load_plan(path, realtime, backend, Machine::current());
}

Result<ThreadPlan> load_plan(const std::string& path, Realtime realtime, L1Backend backend,
                             const Machine& machine) {
  Result<ConfigNode> root = ConfigNode::load(path);
  if (!root) {
    return root.error();
  }
  PlanFile file(root.value());
  bind(file);
  if (Result<void> form = file.root.finish(); !form) {
    return form.error();
  }
  ThreadPlan& plan = file.plan;
  if (realtime == Realtime::off) {
    std::transform(plan.threads.begin(), plan.threads.end(), plan.threads.begin(),
                   without_realtime);
    ThreadSpec& fallback = plan.fallback.emplace(without_realtime({}));
    fallback.name = "unplanned";
    return std::move(plan);
  }
  RuleCheck(file, backend, machine).run();
  if (Result<void> rules = file.root.finish(); !rules) {
    return rules.error();
  }
  return std::move(plan);
}

}  // namespace gstack::rt
