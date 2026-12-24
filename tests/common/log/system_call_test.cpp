#include <gtest/gtest.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "common/log/log.h"
#include "common/metrics/metrics.h"
#include "common/trace/trace.h"

namespace gstack::log {
namespace {

constexpr size_t kRing = 1024;  // records of a thread's ring

// The kernel ends the process at any system call other than the exit. The ring overflows on the
// way, so that path is covered as well.
void log_without_system_calls() {
  attach_thread("strict");
  metrics::Counter& counter = metrics::counter("strict_total");
  metrics::Histogram& histogram = metrics::histogram("strict_us");
  metrics::Gauge& gauge = metrics::gauge("strict");
  const trace::EventId event = trace::event("strict");
  // NOLINTBEGIN(cppcoreguidelines-pro-type-member-init): macros of the kernel
  std::array<sock_filter, 4> filter = {{
      BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, nr)),
      BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_exit_group, 0, 1),
      BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
      BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),
  }};
  // NOLINTEND(cppcoreguidelines-pro-type-member-init)
  const sock_fprog program{.len = filter.size(), .filter = filter.data()};
  if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0 ||
      prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &program) != 0) {
    return;  // the test expects the exit below
  }
  for (uint32_t i = 0; i < 2 * kRing; ++i) {
    set_slot(slot_point(i));
    GSTACK_LOG(phy, error, "i={} text={} real={}", i, std::string_view("abc"), 0.5);
    counter.add();
    histogram.record(i);
    gauge.set(i);
    trace::emit(event, trace::Phase::instant, i);
  }
  syscall(SYS_exit_group, counter.value() == 2 * kRing ? 42 : 1);
}

TEST(LogDeathTest, NoSystemCallInTheCallingThread) {
  EXPECT_EXIT(log_without_system_calls(), testing::ExitedWithCode(42), "");
}

}  // namespace
}  // namespace gstack::log
