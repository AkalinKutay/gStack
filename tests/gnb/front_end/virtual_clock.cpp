#include "tests/gnb/front_end/virtual_clock.h"

#include <linux/futex.h>
#include <pthread.h>
#include <sys/syscall.h>
#include <time.h>

#include <array>
#include <cerrno>
#include <climits>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

// The names are fixed by the --wrap option of the linker.
// NOLINTBEGIN(bugprone-reserved-identifier)
extern "C" {
long __real_syscall(long number, ...);
int __real_clock_gettime(clockid_t clock, timespec* time);
int __real_nanosleep(const timespec* request, timespec* rest);
int __real_pthread_create(pthread_t* thread, const pthread_attr_t* attributes,
                          void* (*entry)(void*), void* argument);
int __real_pthread_join(pthread_t thread, void** result);
}

// Only compiler builtins and plain data: a function of the standard library could be the copy of
// another file, which ThreadSanitizer instruments.
namespace gstack::test {
namespace {

constexpr int64_t kNever = INT64_MAX;
constexpr int64_t kSecond = 1'000'000'000;

long futex(uint32_t* word, int operation, uint32_t value) noexcept {
  return __real_syscall(SYS_futex, word, operation, value, nullptr, nullptr, 0);
}

// Sleeps in the kernel instead of spinning: the threads have fixed priorities.
class Mutex {
 public:
  void lock() noexcept {
    uint32_t free = 0;
    if (__atomic_compare_exchange_n(&word_, &free, 1U, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
      return;
    }
    while (__atomic_exchange_n(&word_, 2U, __ATOMIC_ACQUIRE) != 0) {
      futex(&word_, FUTEX_WAIT_PRIVATE, 2);
    }
  }
  void unlock() noexcept {
    if (__atomic_exchange_n(&word_, 0U, __ATOMIC_RELEASE) == 2) {
      futex(&word_, FUTEX_WAKE_PRIVATE, 1);
    }
  }

 private:
  uint32_t word_ = 0;  // 1: locked, 2: and somebody waits
};

// A thread that sleeps, on its stack.
struct Sleeper {
  enum : uint32_t { kSleeps, kWoken, kTimeout };
  const void* address = nullptr;  // nullptr: nobody wakes it
  int64_t deadline_ns = kNever;
  uint32_t state = kSleeps;
  Sleeper* next = nullptr;
};

struct Child {
  void* (*entry)(void*) = nullptr;
  void* argument = nullptr;
  pthread_t handle{};
  bool used = false, has_ended = false, is_awaited = false;
};

Mutex mutex;
bool active = false;
int64_t now_ns = 0;
int running = 0;  // threads that do not sleep
Sleeper* sleepers = nullptr;
std::array<Child, 32> children;

void wake(Sleeper** link, uint32_t state) noexcept {
  Sleeper* const sleeper = *link;
  *link = sleeper->next;
  ++running;
  uint32_t* const word = &sleeper->state;
  __atomic_store_n(word, state, __ATOMIC_RELEASE);
  futex(word, FUTEX_WAKE_PRIVATE, 1);  // it may be gone already: then nobody is woken
}

// The mutex is held in all of these.
void one_less_runs() noexcept {
  if (--running != 0) {
    return;
  }
  int64_t earliest = kNever;
  for (const Sleeper* s = sleepers; s != nullptr; s = s->next) {
    earliest = s->deadline_ns < earliest ? s->deadline_ns : earliest;
  }
  if (earliest == kNever) {
    std::fputs("virtual clock: all threads sleep and none has a limit\n", stderr);
    std::abort();
  }
  if (earliest > now_ns) {
    __atomic_store_n(&now_ns, earliest, __ATOMIC_RELEASE);
  }
  for (Sleeper** link = &sleepers; *link != nullptr;) {
    if ((*link)->deadline_ns <= now_ns) {
      wake(link, Sleeper::kTimeout);
    } else {
      link = &(*link)->next;
    }
  }
}

// Gives the mutex back. True: woken, false: the time is over.
bool sleep(const void* address, int64_t deadline_ns) noexcept {
  Sleeper self{.address = address, .deadline_ns = deadline_ns};
  Sleeper** last = &sleepers;
  while (*last != nullptr) {
    last = &(*last)->next;
  }
  *last = &self;
  one_less_runs();
  mutex.unlock();
  uint32_t state = Sleeper::kSleeps;
  while ((state = __atomic_load_n(&self.state, __ATOMIC_ACQUIRE)) == Sleeper::kSleeps) {
    futex(&self.state, FUTEX_WAIT_PRIVATE, Sleeper::kSleeps);
  }
  return state == Sleeper::kWoken;
}

int64_t to_ns(const timespec& time) noexcept { return time.tv_sec * kSecond + time.tv_nsec; }

long wait_for_word(const uint32_t* word, uint32_t expected, int64_t deadline_ns) noexcept {
  mutex.lock();
  if (__atomic_load_n(word, __ATOMIC_SEQ_CST) != expected) {
    mutex.unlock();
    errno = EAGAIN;
    return -1;
  }
  if (deadline_ns <= now_ns) {
    mutex.unlock();
    errno = ETIMEDOUT;
    return -1;
  }
  if (sleep(word, deadline_ns)) {
    return 0;
  }
  errno = ETIMEDOUT;
  return -1;
}

long wake_word(const uint32_t* word, long most) noexcept {
  long count = 0;
  mutex.lock();
  for (Sleeper** link = &sleepers; *link != nullptr && count < most;) {
    if ((*link)->address == word) {
      wake(link, Sleeper::kWoken);
      ++count;
    } else {
      link = &(*link)->next;
    }
  }
  mutex.unlock();
  return count;
}

void* run_child(void* record) noexcept {
  auto& child = *static_cast<Child*>(record);
  void* const result = child.entry(child.argument);
  mutex.lock();
  child.has_ended = true;
  running += child.is_awaited ? 1 : 0;  // the thread in pthread_join()
  one_less_runs();
  mutex.unlock();
  return result;
}

}  // namespace

VirtualClock::VirtualClock() noexcept {
  timespec real{};
  __real_clock_gettime(CLOCK_MONOTONIC, &real);
  now_ns = to_ns(real);
  running = 1;
  __atomic_store_n(&active, true, __ATOMIC_RELEASE);
}

VirtualClock::~VirtualClock() {
  __atomic_store_n(&active, false, __ATOMIC_RELEASE);
  if (running != 1 || sleepers != nullptr) {
    std::fputs("virtual clock: a thread outlives it\n", stderr);
    std::abort();
  }
}

}  // namespace gstack::test

extern "C" {

[[gnu::used]] int __wrap_clock_gettime(clockid_t clock, timespec* time) {
  using namespace gstack::test;
  if (clock != CLOCK_MONOTONIC || !__atomic_load_n(&active, __ATOMIC_ACQUIRE)) {
    return __real_clock_gettime(clock, time);
  }
  const int64_t now = __atomic_load_n(&now_ns, __ATOMIC_ACQUIRE);
  *time = {.tv_sec = now / kSecond, .tv_nsec = now % kSecond};
  return 0;
}

[[gnu::used]] int __wrap_nanosleep(const timespec* request, timespec* rest) {
  using namespace gstack::test;
  if (!__atomic_load_n(&active, __ATOMIC_ACQUIRE)) {
    return __real_nanosleep(request, rest);
  }
  mutex.lock();
  sleep(nullptr, now_ns + to_ns(*request));
  return 0;
}

[[gnu::used]] long __wrap_syscall(long number, ...) {
  using namespace gstack::test;
  va_list list;
  va_start(list, number);
  if (number != SYS_futex || !__atomic_load_n(&active, __ATOMIC_ACQUIRE)) {
    std::array<long, 6> a{};
    for (long& argument : a) {
      argument = va_arg(list, long);
    }
    va_end(list);
    return __real_syscall(number, a[0], a[1], a[2], a[3], a[4], a[5]);
  }
  const auto* const word = static_cast<const uint32_t*>(va_arg(list, const void*));
  const int operation = va_arg(list, int) & FUTEX_CMD_MASK;
  const int value = va_arg(list, int);
  const auto* const limit = static_cast<const timespec*>(va_arg(list, const void*));
  va_end(list);
  if (operation == FUTEX_WAKE) {
    return wake_word(word, value);
  }
  // FUTEX_WAIT has a relative limit; nobody uses one.
  if (operation == FUTEX_WAIT_BITSET || (operation == FUTEX_WAIT && limit == nullptr)) {
    return wait_for_word(word, static_cast<uint32_t>(value),
                         limit == nullptr ? kNever : to_ns(*limit));
  }
  std::fputs("virtual clock: unknown use of a futex\n", stderr);
  std::abort();
}

[[gnu::used]] int __wrap_pthread_create(pthread_t* thread, const pthread_attr_t* attributes,
                                        void* (*entry)(void*), void* argument) {
  using namespace gstack::test;
  if (!__atomic_load_n(&active, __ATOMIC_ACQUIRE)) {
    return __real_pthread_create(thread, attributes, entry, argument);
  }
  // It counts from now on, not from when it gets a CPU.
  mutex.lock();
  Child* child = nullptr;
  for (Child& candidate : children) {
    child = child == nullptr && !candidate.used ? &candidate : child;
  }
  if (child == nullptr) {
    std::fputs("virtual clock: too many threads\n", stderr);
    std::abort();
  }
  *child = {.entry = entry, .argument = argument, .handle = {}, .used = true};
  ++running;
  mutex.unlock();
  const int error = __real_pthread_create(thread, attributes, run_child, child);
  mutex.lock();
  if (error == 0) {
    child->handle = *thread;
  } else {
    child->used = false;
    --running;
  }
  mutex.unlock();
  return error;
}

[[gnu::used]] int __wrap_pthread_join(pthread_t thread, void** result) {
  using namespace gstack::test;
  if (!__atomic_load_n(&active, __ATOMIC_ACQUIRE)) {
    return __real_pthread_join(thread, result);
  }
  mutex.lock();
  Child* child = nullptr;
  for (Child& candidate : children) {
    child = candidate.used && pthread_equal(candidate.handle, thread) != 0 ? &candidate : child;
  }
  if (child != nullptr && !child->has_ended) {
    child->is_awaited = true;
    one_less_runs();
  }
  mutex.unlock();
  const int error = __real_pthread_join(thread, result);
  if (child != nullptr) {
    mutex.lock();
    child->used = false;
    mutex.unlock();
  }
  return error;
}

}  // extern "C"
// NOLINTEND(bugprone-reserved-identifier)
