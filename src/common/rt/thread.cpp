#include "common/rt/thread.h"

#include <pthread.h>
#include <sched.h>
#include <sys/resource.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cerrno>
#include <climits>
#include <optional>
#include <system_error>
#include <utility>

#include "common/rt/guard.h"
#include "common/types.h"

namespace gstack::rt {

constinit thread_local uint8_t detail::current_index = 0;

namespace {

constexpr size_t kMaxNameLength = 15;  // pthread_setname_np(3)
constexpr int kPending = -1;

// Bit i: index i is taken. Index 0 belongs to the threads that rt::Thread did not start.
constinit std::atomic<uint32_t> used_indices{1};
static_assert(kMaxThreads == 32);

constinit std::array<std::atomic<StartHook>, 4> start_hooks{};

std::optional<uint8_t> take_index() noexcept {
  uint32_t used = used_indices.load(std::memory_order_relaxed);
  while (used != UINT32_MAX) {
    const int index = std::countr_one(used);
    // acquire: pairs with the release in return_index(); the per-thread data of the previous
    // holder is complete.
    if (used_indices.compare_exchange_weak(used, used | uint32_t{1} << index,
                                           std::memory_order_acquire, std::memory_order_relaxed)) {
      return static_cast<uint8_t>(index);
    }
  }
  return std::nullopt;
}

void return_index(uint8_t index) noexcept {
  used_indices.fetch_and(~(uint32_t{1} << index), std::memory_order_release);
}

std::string describe(int error) { return std::generic_category().message(error); }

Error failure(const ThreadSpec& spec, Errc code, const std::string& reason) {
  return Error{code, "thread '" + spec.name + "': " + reason};
}

std::optional<Error> check_spec(const ThreadSpec& spec) {
  const auto invalid = [&](const std::string& reason) {
    return failure(spec, Errc::invalid_argument, reason);
  };
  if (spec.name.empty() || spec.name.size() > kMaxNameLength) {
    return invalid("the name must have 1 to 15 characters");
  }
  const bool fifo = spec.policy == SchedPolicy::fifo;
  if (fifo ? (spec.priority < 1 || spec.priority > 99) : spec.priority != 0) {
    return invalid("priority " + std::to_string(spec.priority) + " does not fit the policy");
  }
  if (spec.nice < -20 || spec.nice > 19 || (fifo && spec.nice != 0)) {
    return invalid("nice " + std::to_string(spec.nice) + " does not fit the policy");
  }
  if (size_t{spec.stack_kib} * 1024 < static_cast<size_t>(PTHREAD_STACK_MIN)) {
    return invalid("the stack is too small");
  }
  return std::nullopt;
}

cpu_set_t to_cpu_set(const CpuSet& cpus) noexcept {
  cpu_set_t set;
  CPU_ZERO(&set);
  for (size_t cpu = 0; cpu < cpus.size(); ++cpu) {
    if (cpus[cpu]) {
      CPU_SET(cpu, &set);
    }
  }
  return set;
}

class Attributes {
 public:
  Attributes() noexcept { pthread_attr_init(&attr_); }
  Attributes(const Attributes&) = delete;
  Attributes& operator=(const Attributes&) = delete;
  ~Attributes() { pthread_attr_destroy(&attr_); }

  // 0 or an error number.
  int set(const ThreadSpec& spec) noexcept {
    const auto page = static_cast<size_t>(sysconf(_SC_PAGESIZE));
    int error =
        pthread_attr_setstacksize(&attr_, (size_t{spec.stack_kib} * 1024 + page - 1) / page * page);
    if (error == 0) {
      error = pthread_attr_setinheritsched(&attr_, PTHREAD_EXPLICIT_SCHED);
    }
    if (error == 0) {
      error = pthread_attr_setschedpolicy(
          &attr_, spec.policy == SchedPolicy::fifo ? SCHED_FIFO : SCHED_OTHER);
    }
    if (error == 0) {
      const sched_param param{.sched_priority = spec.priority};
      error = pthread_attr_setschedparam(&attr_, &param);
    }
    if (error == 0 && spec.cpus.any()) {
      const cpu_set_t cpus = to_cpu_set(spec.cpus);
      error = pthread_attr_setaffinity_np(&attr_, sizeof(cpus), &cpus);
    }
    return error;
  }

  const pthread_attr_t* get() const noexcept { return &attr_; }

 private:
  pthread_attr_t attr_{};
};

// The kernel drops CPUs that do not exist or are offline from a mask without an error.
bool mask_in_force(const CpuSet& cpus) noexcept {
  const cpu_set_t wanted = to_cpu_set(cpus);
  cpu_set_t actual;
  CPU_ZERO(&actual);
  return pthread_getaffinity_np(pthread_self(), sizeof(actual), &actual) == 0 &&
         CPU_EQUAL(&wanted, &actual) != 0;
}

// A new thread starts with the value of its creator, which may differ from 0. Returns 0 or an error
// number. On Linux the process number 0 means the calling thread.
int set_nice(int nice) noexcept {
  return getpriority(PRIO_PROCESS, 0) == nice || setpriority(PRIO_PROCESS, 0, nice) == 0 ? 0
                                                                                         : errno;
}

// Touches the rest of the stack, so that the real-time path never takes a page fault there.
[[gnu::noinline]] void touch_stack() noexcept {
  pthread_attr_t attr;
  void* lowest = nullptr;
  size_t size = 0;
  if (pthread_getattr_np(pthread_self(), &attr) != 0) {
    return;
  }
  pthread_attr_getstack(&attr, &lowest, &size);
  pthread_attr_destroy(&attr);

  // Downwards from at least one page below this frame. lowest is the start of a page. Not from the
  // address of a local: ASan's use-after-return check keeps the locals outside the stack.
  const ptrdiff_t page = sysconf(_SC_PAGESIZE);
  const volatile char* const frame = static_cast<char*>(__builtin_frame_address(0));
  volatile char* const base = static_cast<char*>(lowest);
  for (ptrdiff_t offset = (frame - base) / page * page - page; offset >= 0; offset -= page) {
    base[offset] = 0;
  }
}

}  // namespace

void add_start_hook(StartHook hook) noexcept {
  for (std::atomic<StartHook>& slot : start_hooks) {
    StartHook expected = nullptr;
    // release: whatever the hook reads was set up before it was registered.
    if (slot.compare_exchange_strong(expected, hook, std::memory_order_release,
                                     std::memory_order_relaxed) ||
        expected == hook) {
      return;
    }
  }
  GSTACK_ASSERT(false && "too many start hooks");
}

struct Thread::State {
  ThreadSpec spec;
  Entry entry;
  void* ctx;
  uint8_t index;
  std::atomic<bool> stop{false};
  std::atomic<int> started{kPending};  // then 0 or the error number of the new thread's set-up
  pthread_t handle{};

  ~State() { return_index(index); }
};

void* Thread::run(void* state) noexcept {
  State& self = *static_cast<State*>(state);
  const ThreadSpec& spec = self.spec;
  int error = 0;
  if (spec.cpus.any() && !mask_in_force(spec.cpus)) {
    error = ENODEV;
  } else if (spec.policy == SchedPolicy::other) {
    error = set_nice(spec.nice);
  }
  if (error == 0) {
    pthread_setname_np(pthread_self(), spec.name.c_str());
    detail::current_index = self.index;
    touch_stack();
    for (const std::atomic<StartHook>& slot : start_hooks) {
      if (const StartHook hook = slot.load(std::memory_order_acquire); hook != nullptr) {
        hook(spec.name);
      }
    }
  }
  self.started.store(error, std::memory_order_release);
  self.started.notify_one();
  if (error != 0) {
    return nullptr;
  }

  // The threads of an external library do not follow our rules; the entry of such a spec only
  // calls into the library (platform.md 2.4).
  if (spec.policy == SchedPolicy::fifo && !spec.external) {
    const RtScope scope;
    self.entry(self.ctx, self.stop);
  } else {
    self.entry(self.ctx, self.stop);
  }
  return nullptr;
}

Result<Thread> Thread::start(const ThreadSpec& spec, Entry entry, void* ctx) {
  if (std::optional<Error> error = check_spec(spec)) {
    return *std::move(error);
  }
  const std::optional<uint8_t> index = take_index();
  if (!index) {
    return failure(spec, Errc::no_resource,
                   "more than " + std::to_string(kMaxThreads - 1) + " threads");
  }
  std::unique_ptr<State> state(new State{spec, entry, ctx, *index});

  Attributes attributes;
  int error = attributes.set(spec);
  if (error == 0) {
    error = pthread_create(&state->handle, attributes.get(), &Thread::run, state.get());
  }
  if (error == 0) {
    state->started.wait(kPending, std::memory_order_acquire);
    error = state->started.load(std::memory_order_acquire);
    if (error != 0) {
      pthread_join(state->handle, nullptr);
    }
  }
  if (error == 0) {
    return Thread(std::move(state));
  }
  if (error == EPERM || error == EACCES) {
    return failure(spec, Errc::permission_denied,
                   spec.policy == SchedPolicy::fifo
                       ? "no permission for SCHED_FIFO priority " + std::to_string(spec.priority) +
                             " (RLIMIT_RTPRIO)"
                       : "no permission for nice " + std::to_string(spec.nice) + " (RLIMIT_NICE)");
  }
  if (spec.cpus.any() && (error == ENODEV || error == EINVAL)) {
    return failure(spec, Errc::invalid_argument, "a CPU of its mask is missing or offline");
  }
  return failure(spec, Errc::no_resource, describe(error));
}

Thread::Thread(std::unique_ptr<State> state) noexcept : state_(std::move(state)) {}

Thread::Thread(Thread&& other) noexcept = default;

Thread& Thread::operator=(Thread&& other) noexcept {
  Thread incoming(std::move(other));
  std::swap(state_, incoming.state_);  // the thread held so far ends with incoming
  return *this;
}

Thread::~Thread() {
  request_stop();
  join();
}

void Thread::request_stop() noexcept {
  if (state_ != nullptr) {
    state_->stop.store(true, std::memory_order_release);
  }
}

void Thread::join() noexcept {
  if (state_ != nullptr) {
    // Fails only for a thread that joins itself.
    GSTACK_ASSERT(pthread_join(state_->handle, nullptr) == 0);
    state_.reset();
  }
}

}  // namespace gstack::rt
