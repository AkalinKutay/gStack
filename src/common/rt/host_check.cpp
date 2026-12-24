#include "common/rt/host_check.h"

#include <sys/mman.h>

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <system_error>
#include <utility>

#include "common/rt/cpu_list.h"
#include "common/rt/permissions.h"

namespace gstack::rt {
namespace {

namespace fs = std::filesystem;

// Fixed values of platform.md 2.8 and orin-nx.md 2.6 that no plan changes.
constexpr uint64_t kHugePages = 128;
constexpr std::string_view kRtRuntimeUs = "950000";
constexpr std::string_view kIsolationFlags = "managed_irq,domain,";
constexpr uint64_t kGiB = uint64_t{1} << 30;

constexpr std::string_view kIrqThreadScheduler = "fifo 96";  // platform.md 2.7

constexpr std::string_view kNotSet = "not set";

uint64_t memlock_bytes(const ThreadPlan& plan) noexcept {
  return plan.arch == "aarch64" ? 2 * kGiB : kGiB;
}

// First line of a file in /proc or /sys; nullopt if it cannot be read.
std::optional<std::string> read_line(const fs::path& path) {
  std::ifstream file(path);
  std::string line;
  if (!file || (!std::getline(file, line) && !file.eof())) {
    return std::nullopt;
  }
  return line;
}

uint64_t to_number(std::string_view text) noexcept {
  uint64_t value = 0;
  std::from_chars(text.data(), text.data() + text.size(), value);
  return value;
}

std::vector<std::string> split(std::string_view text, char separator) {
  std::vector<std::string> parts;
  while (!text.empty()) {
    const size_t end = std::min(text.find(separator), text.size());
    if (end != 0) {
      parts.emplace_back(text.substr(0, end));
    }
    text.remove_prefix(std::min(end + 1, text.size()));
  }
  return parts;
}

// "managed_irq,domain,0-7": the flags sorted and the CPUs as one list, so that the order and the
// notation do not matter.
std::string normalized(const std::string& value) {
  std::vector<std::string> flags;
  std::string cpus;
  for (const std::string& part : split(value, ',')) {
    if (part.front() >= '0' && part.front() <= '9') {
      cpus.append(cpus.empty() ? "" : ",").append(part);
    } else {
      flags.push_back(part);
    }
  }
  std::sort(flags.begin(), flags.end());
  std::string text;
  for (const std::string& flag : flags) {
    text.append(flag).append(",");
  }
  const std::optional<CpuSet> set = parse_cpu_list(cpus);
  return text + (set ? format_cpu_list(*set) : cpus);
}

class HostCheck {
 public:
  HostCheck(const ThreadPlan& plan, const std::string& root) : plan_(plan), root_(root) {}

  std::vector<HostDeviation> run(std::span<const std::string_view> own_threads) {
    kernel_parameters();
    xhci_interrupts();
    c_states();
    frequencies();
    memory_and_limits(own_threads);
    power();
    return std::move(found_);
  }

 private:
  void add(std::string setting, std::string expected, std::string actual) {
    found_.push_back({std::move(setting), std::move(expected), std::move(actual)});
  }

  std::optional<std::string> read(const std::string& path) const { return read_line(root_ + path); }

  void expect(const std::string& path, std::string_view expected) {
    const std::string actual = read(path).value_or("not readable");
    if (actual != expected) {
      add(path, std::string(expected), actual);
    }
  }

  // The same file of several CPUs; those with the same wrong value make one deviation.
  void expect_per_cpu(const CpuSet& cpus, const std::string& file, const std::string& expected) {
    std::map<std::string, CpuSet> wrong;
    for (size_t cpu = 0; cpu < cpus.size(); ++cpu) {
      if (cpus[cpu]) {
        const std::string path = "/sys/devices/system/cpu/cpu" + std::to_string(cpu) + "/" + file;
        if (const std::string actual = read(path).value_or("not readable"); actual != expected) {
          wrong[actual].set(cpu);
        }
      }
    }
    for (const auto& [actual, set] : wrong) {
      add("/sys/devices/system/cpu/cpu{" + format_cpu_list(set) + "}/" + file, expected, actual);
    }
  }

  void kernel_parameters() {
    std::map<std::string, std::string> actual;
    for (const std::string& word : split(read("/proc/cmdline").value_or(""), ' ')) {
      if (const size_t equals = word.find('='); equals != std::string::npos) {
        actual[word.substr(0, equals)] = word.substr(equals + 1);  // the kernel takes the last one
      }
    }
    const auto expect_parameter = [&](const std::string& name, const std::string& expected) {
      const auto it = actual.find(name);
      if (it == actual.end() || normalized(it->second) != normalized(expected)) {
        add("kernel parameter " + name, expected,
            it == actual.end() ? std::string(kNotSet) : it->second);
      }
    };
    expect_parameter("isolcpus", std::string(kIsolationFlags) + format_cpu_list(plan_.isolated));
    if (plan_.nohz_full.any()) {
      expect_parameter("nohz_full", format_cpu_list(plan_.nohz_full));
    }
    if (plan_.rcu_nocbs.any()) {
      expect_parameter("rcu_nocbs", format_cpu_list(plan_.rcu_nocbs));
    }
    expect_parameter("irqaffinity", format_cpu_list(plan_.irq_affinity));
    // A PREEMPT_RT kernel has no preempt= and preempts everywhere.
    if (!plan_.preempt.empty() && !is_rt_kernel()) {
      expect_parameter("preempt", plan_.preempt);
    }
  }

  void xhci_interrupts() {
    std::vector<std::string> numbers;
    std::ifstream file(root_ + "/proc/interrupts");
    for (std::string line; std::getline(file, line);) {
      // "xhci_hcd" on x86, "xhci-hcd:usb1" on Tegra.
      if (line.find("xhci_hcd") != std::string::npos ||
          line.find("xhci-hcd") != std::string::npos) {
        const size_t begin = line.find_first_not_of(' ');
        numbers.push_back(line.substr(begin, line.find(':') - begin));
      }
    }
    if (numbers.empty()) {
      add("/proc/interrupts", "an xHCI interrupt", "none");
      return;
    }
    const std::optional<std::vector<std::string>> balancer = irqbalance_arguments();
    for (const std::string& number : numbers) {
      expect("/proc/irq/" + number + "/smp_affinity_list", std::to_string(plan_.xhci_irq_cpu));
      const std::string ban = "--banirq=" + number;
      if (balancer && std::find(balancer->begin(), balancer->end(), ban) == balancer->end()) {
        add("irqbalance", ban, std::string(kNotSet));
      }
      if (is_rt_kernel()) {
        const std::string actual = irq_thread_scheduler(number);
        if (actual != kIrqThreadScheduler) {
          add("thread of interrupt " + number, std::string(kIrqThreadScheduler), actual);
        }
      }
    }
  }

  bool is_rt_kernel() const { return read("/sys/kernel/realtime") == "1"; }

  // On a PREEMPT_RT kernel the interrupt handler is a thread, "irq/125-xhci_hcd", with priority 50;
  // it has to run before every thread of ours (platform.md 2.7).
  std::string irq_thread_scheduler(const std::string& number) const {
    std::error_code error;
    for (const fs::directory_entry& entry : fs::directory_iterator(root_ + "/proc", error)) {
      const std::string name = read_line(entry.path() / "comm").value_or("");
      if (!name.starts_with("irq/" + number + "-")) {
        continue;
      }
      // proc(5): fields 40 and 41 are priority and policy; after the name follows field 3.
      const std::string stat = read_line(entry.path() / "stat").value_or("");
      const size_t end_of_name = stat.rfind(") ");
      if (end_of_name == std::string::npos) {
        break;
      }
      const std::vector<std::string> fields = split(stat.substr(end_of_name + 2), ' ');
      if (fields.size() < 39) {
        break;
      }
      return fields[38] == "1" ? "fifo " + fields[37] : "not fifo";
    }
    return "missing";
  }

  // nullopt: irqbalance does not run.
  std::optional<std::vector<std::string>> irqbalance_arguments() const {
    std::error_code error;
    for (const fs::directory_entry& entry : fs::directory_iterator(root_ + "/proc", error)) {
      if (read_line(entry.path() / "comm") == "irqbalance") {
        std::ifstream file(entry.path() / "cmdline");
        std::vector<std::string> arguments;
        for (std::string argument; std::getline(file, argument, '\0');) {
          if (!argument.empty()) {
            arguments.push_back(argument);
          }
        }
        return arguments;
      }
    }
    return std::nullopt;
  }

  void c_states() {
    expect_per_cpu(plan_.pm_qos_cpus, "power/pm_qos_resume_latency_us",
                   std::to_string(plan_.pm_qos_resume_latency_us));
  }

  void frequencies() {
    for (const CoreClassSpec* core : {&plan_.p, &plan_.e}) {
      const std::string khz = std::to_string(core->khz);
      expect_per_cpu(core->cpus, "cpufreq/scaling_min_freq", khz);
      expect_per_cpu(core->cpus, "cpufreq/scaling_max_freq", khz);
      // jetson_clocks fixes the clocks without changing the governor (orin-nx.md 2.6).
      if (plan_.power.nvpmodel < 0) {
        expect_per_cpu(core->cpus, "cpufreq/scaling_governor", "performance");
      }
    }
  }

  void memory_and_limits(std::span<const std::string_view> own_threads) {
    const std::string huge_pages = "/proc/sys/vm/nr_hugepages";
    if (plan_.page_size == PageSize::k2M) {
      const std::string actual = read(huge_pages).value_or("not readable");
      if (to_number(actual) < kHugePages) {
        add(huge_pages, "at least " + std::to_string(kHugePages), actual);
      }
    }
    expect("/proc/sys/kernel/sched_rt_runtime_us", kRtRuntimeUs);

    int priority = 0, nice = 0;
    for (const ThreadSpec& thread : plan_.threads) {
      if (own_threads.empty() ||
          std::find(own_threads.begin(), own_threads.end(), thread.name) != own_threads.end()) {
        priority = std::max(priority, thread.priority);
        nice = std::min(nice, thread.nice);
      }
    }
    const Permissions permitted = Permissions::current();
    if (permitted.max_fifo_priority < priority) {
      add("RLIMIT_RTPRIO", "at least " + std::to_string(priority),
          std::to_string(permitted.max_fifo_priority));
    }
    if (permitted.min_nice > nice) {
      add("RLIMIT_NICE", "nice " + std::to_string(nice),
          "nice " + std::to_string(permitted.min_nice));
    }
    if (permitted.locked_bytes < memlock_bytes(plan_)) {
      add("RLIMIT_MEMLOCK", "at least " + std::to_string(memlock_bytes(plan_)) + " bytes",
          std::to_string(permitted.locked_bytes) + " bytes");
    }
  }

  void power() {
    // A machine without battery has no mains supply in sysfs.
    std::error_code error;
    for (const fs::directory_entry& entry :
         fs::directory_iterator(root_ + "/sys/class/power_supply", error)) {
      if (read_line(entry.path() / "type") == "Mains") {
        expect("/sys/class/power_supply/" + entry.path().filename().string() + "/online", "1");
      }
    }
    if (plan_.power.nvpmodel < 0) {
      return;
    }
    std::string mode = std::to_string(plan_.power.nvpmodel);
    mode.insert(0, 4 - std::min<size_t>(mode.size(), 4), '0');
    const std::string status = "/var/lib/nvpmodel/status";  // "pmode:0004 fmode:..."
    const std::vector<std::string> words = split(read(status).value_or(""), ' ');
    if (words.empty() || words.front() != "pmode:" + mode) {
      add(status, "pmode:" + mode, words.empty() ? "not readable" : words.front());
    }
    gpu_clock();
  }

  void gpu_clock() {
    const std::string devfreq = "/sys/class/devfreq";
    const std::string expected = std::to_string(plan_.power.gpu_mhz) + " MHz";
    std::error_code error;
    for (const fs::directory_entry& entry : fs::directory_iterator(root_ + devfreq, error)) {
      const std::string name = entry.path().filename().string();
      if (!name.ends_with(".gpu")) {
        continue;
      }
      for (const char* file : {"/min_freq", "/max_freq"}) {
        std::string path = devfreq;
        path.append("/").append(name).append(file);
        const std::string hz = read(path).value_or("not readable");
        if (to_number(hz) / 1'000'000 != plan_.power.gpu_mhz) {
          add(path, expected, std::to_string(to_number(hz) / 1'000'000) + " MHz");
        }
      }
      return;
    }
    add(devfreq, "a GPU", "none");
  }

  const ThreadPlan& plan_;
  const std::string& root_;
  std::vector<HostDeviation> found_;
};

}  // namespace

std::vector<HostDeviation> find_deviations(const ThreadPlan& plan,
                                           std::span<const std::string_view> own_threads,
                                           const std::string& root) {
  return HostCheck(plan, root).run(own_threads);
}

Result<std::vector<std::string>> check_host(ThreadPlan& plan, Realtime realtime,
                                            std::span<const std::string_view> own_threads,
                                            const std::string& root) {
  std::vector<std::string> lines;
  if (realtime == Realtime::off) {
    return lines;
  }
  for (const HostDeviation& d : find_deviations(plan, own_threads, root)) {
    lines.push_back(d.setting + ": expected " + d.expected + ", is " + d.actual);
  }
  if (realtime == Realtime::strict && !lines.empty()) {
    std::string message = "the host is not set up for realtime: strict (scripts/host/rt.sh)";
    for (const std::string& line : lines) {
      message.append("\n").append(line);
    }
    return Error{Errc::invalid_state, std::move(message)};
  }
  const int min_nice = Permissions::current().min_nice;
  for (ThreadSpec& thread : plan.threads) {
    thread.nice = std::max(thread.nice, min_nice);
  }
  return lines;
}

Result<std::string> lock_memory(Realtime realtime) {
  if (realtime == Realtime::off || mlockall(MCL_CURRENT | MCL_FUTURE) == 0) {
    return std::string();
  }
  std::string message = "mlockall: " + std::generic_category().message(errno);
  if (realtime == Realtime::strict) {
    return Error{Errc::permission_denied, std::move(message)};
  }
  return message;
}

}  // namespace gstack::rt
