// The library behind common/rt/guard.h. It defines the functions the real-time path must not call
// and is searched before libc: linked into the program or loaded with LD_PRELOAD. Each function
// reports the call if the thread is being checked and otherwise forwards it.

#include <dlfcn.h>
#include <execinfo.h>
#include <malloc.h>
#include <pthread.h>
#include <semaphore.h>
#include <sys/prctl.h>
#include <unistd.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <ctime>

#include "common/rt/guard.h"
#include "tests/common/rt_guard/scopes.h"

// dlsym() allocates, so the functions it needs itself cannot be looked up with it.
// NOLINTBEGIN(bugprone-reserved-identifier): names of glibc
extern "C" {
void* __libc_malloc(size_t size) noexcept;
void* __libc_calloc(size_t count, size_t size) noexcept;
void* __libc_realloc(void* old, size_t size) noexcept;
void __libc_free(void* ptr) noexcept;
}
// NOLINTEND(bugprone-reserved-identifier)

namespace {

// initial-exec: the default model of a shared library allocates on the first access of a thread.
[[gnu::tls_model("initial-exec")]] thread_local bool checking = false;

std::atomic<unsigned long> scopes{0};  // how often a check was switched on

constexpr int kMaxFrames = 32;

// backtrace() loads libgcc on its first call; that must not happen while a violation is reported.
[[gnu::constructor]] void load_unwinder() {
  std::array<void*, 1> frame{};
  backtrace(frame.data(), 1);
}

[[noreturn]] void report(const char* function) noexcept {
  checking = false;  // the report itself is free to allocate
  std::array<char, 16> thread{};
  prctl(PR_GET_NAME, thread.data());
  std::fprintf(stderr, "rt_guard: %s() on the real-time path, thread '%s' (platform.md 8.2)\n",
               function, thread.data());
  std::array<void*, kMaxFrames> frames{};
  backtrace_symbols_fd(frames.data(), backtrace(frames.data(), kMaxFrames), STDERR_FILENO);
  std::abort();
}

void check(const char* function) noexcept {
  if (checking) {
    report(function);
  }
}

// The definition in libc that this library hides. Not RTLD_NEXT: glibc 2.35 then returns the oldest
// version of a symbol, and the old pthread_cond_wait has another layout of pthread_cond_t.
void* load_from_libc(std::atomic<void*>& cache, const char* name) noexcept {
  void* function = cache.load(std::memory_order_relaxed);  // relaxed: every thread finds the same
  if (function == nullptr) {
    void* const libc = dlopen("libc.so.6", RTLD_LAZY | RTLD_NOLOAD);
    function = libc != nullptr ? dlsym(libc, name) : nullptr;
    if (function == nullptr) {
      std::fprintf(stderr, "rt_guard: no definition of %s()\n", name);
      std::abort();
    }
    cache.store(function, std::memory_order_relaxed);
  }
  return function;
}

}  // namespace

#define GSTACK_FORWARD(name, ...)                                                           \
  do {                                                                                      \
    static constinit std::atomic<void*> original{nullptr};                                  \
    return reinterpret_cast<decltype(&name)>(load_from_libc(original, #name))(__VA_ARGS__); \
  } while (false)

extern "C" {

bool gstack_rt_guard_check(bool on) noexcept {
  const bool before = checking;
  checking = on;
  if (on) {
    scopes.fetch_add(1, std::memory_order_relaxed);
  }
  return before;
}

unsigned long gstack_rt_guard_scopes() noexcept { return scopes.load(std::memory_order_relaxed); }

void* malloc(size_t size) noexcept {
  check("malloc");
  return __libc_malloc(size);
}

void* calloc(size_t count, size_t size) noexcept {
  check("calloc");
  return __libc_calloc(count, size);
}

void* realloc(void* old, size_t size) noexcept {
  check("realloc");
  return __libc_realloc(old, size);
}

void free(void* ptr) noexcept {
  if (ptr != nullptr) {  // free(nullptr) does not touch the heap
    check("free");
    __libc_free(ptr);
  }
}

void* reallocarray(void* old, size_t count, size_t size) noexcept {
  check("reallocarray");
  GSTACK_FORWARD(reallocarray, old, count, size);
}

int posix_memalign(void** out, size_t align, size_t size) noexcept {
  check("posix_memalign");
  GSTACK_FORWARD(posix_memalign, out, align, size);
}

void* aligned_alloc(size_t align, size_t size) noexcept {
  check("aligned_alloc");
  GSTACK_FORWARD(aligned_alloc, align, size);
}

void* memalign(size_t align, size_t size) noexcept {
  check("memalign");
  GSTACK_FORWARD(memalign, align, size);
}

void* valloc(size_t size) noexcept {
  check("valloc");
  GSTACK_FORWARD(valloc, size);
}

void* pvalloc(size_t size) noexcept {
  check("pvalloc");
  GSTACK_FORWARD(pvalloc, size);
}

int pthread_create(pthread_t* thread, const pthread_attr_t* attr, void* (*entry)(void*),
                   void* arg) noexcept {
  check("pthread_create");
  GSTACK_FORWARD(pthread_create, thread, attr, entry, arg);
}

int pthread_join(pthread_t thread, void** result) {
  check("pthread_join");
  GSTACK_FORWARD(pthread_join, thread, result);
}

int pthread_timedjoin_np(pthread_t thread, void** result, const timespec* deadline) {
  check("pthread_timedjoin_np");
  GSTACK_FORWARD(pthread_timedjoin_np, thread, result, deadline);
}

int pthread_clockjoin_np(pthread_t thread, void** result, clockid_t clock,
                         const timespec* deadline) {
  check("pthread_clockjoin_np");
  GSTACK_FORWARD(pthread_clockjoin_np, thread, result, clock, deadline);
}

// Reported even if the mutex is free: whether it is depends on the other threads.
int pthread_mutex_lock(pthread_mutex_t* mutex) noexcept {
  check("pthread_mutex_lock");
  GSTACK_FORWARD(pthread_mutex_lock, mutex);
}

int pthread_mutex_timedlock(pthread_mutex_t* mutex, const timespec* deadline) noexcept {
  check("pthread_mutex_timedlock");
  GSTACK_FORWARD(pthread_mutex_timedlock, mutex, deadline);
}

int pthread_mutex_clocklock(pthread_mutex_t* mutex, clockid_t clock,
                            const timespec* deadline) noexcept {
  check("pthread_mutex_clocklock");
  GSTACK_FORWARD(pthread_mutex_clocklock, mutex, clock, deadline);
}

int pthread_spin_lock(pthread_spinlock_t* lock) noexcept {
  check("pthread_spin_lock");
  GSTACK_FORWARD(pthread_spin_lock, lock);
}

int pthread_rwlock_rdlock(pthread_rwlock_t* lock) noexcept {
  check("pthread_rwlock_rdlock");
  GSTACK_FORWARD(pthread_rwlock_rdlock, lock);
}

int pthread_rwlock_wrlock(pthread_rwlock_t* lock) noexcept {
  check("pthread_rwlock_wrlock");
  GSTACK_FORWARD(pthread_rwlock_wrlock, lock);
}

int pthread_rwlock_timedrdlock(pthread_rwlock_t* lock, const timespec* deadline) noexcept {
  check("pthread_rwlock_timedrdlock");
  GSTACK_FORWARD(pthread_rwlock_timedrdlock, lock, deadline);
}

int pthread_rwlock_timedwrlock(pthread_rwlock_t* lock, const timespec* deadline) noexcept {
  check("pthread_rwlock_timedwrlock");
  GSTACK_FORWARD(pthread_rwlock_timedwrlock, lock, deadline);
}

int pthread_rwlock_clockrdlock(pthread_rwlock_t* lock, clockid_t clock,
                               const timespec* deadline) noexcept {
  check("pthread_rwlock_clockrdlock");
  GSTACK_FORWARD(pthread_rwlock_clockrdlock, lock, clock, deadline);
}

int pthread_rwlock_clockwrlock(pthread_rwlock_t* lock, clockid_t clock,
                               const timespec* deadline) noexcept {
  check("pthread_rwlock_clockwrlock");
  GSTACK_FORWARD(pthread_rwlock_clockwrlock, lock, clock, deadline);
}

int pthread_cond_wait(pthread_cond_t* cond, pthread_mutex_t* mutex) {
  check("pthread_cond_wait");
  GSTACK_FORWARD(pthread_cond_wait, cond, mutex);
}

int pthread_cond_timedwait(pthread_cond_t* cond, pthread_mutex_t* mutex, const timespec* deadline) {
  check("pthread_cond_timedwait");
  GSTACK_FORWARD(pthread_cond_timedwait, cond, mutex, deadline);
}

int pthread_cond_clockwait(pthread_cond_t* cond, pthread_mutex_t* mutex, clockid_t clock,
                           const timespec* deadline) {
  check("pthread_cond_clockwait");
  GSTACK_FORWARD(pthread_cond_clockwait, cond, mutex, clock, deadline);
}

int pthread_barrier_wait(pthread_barrier_t* barrier) noexcept {
  check("pthread_barrier_wait");
  GSTACK_FORWARD(pthread_barrier_wait, barrier);
}

int sem_wait(sem_t* semaphore) {
  check("sem_wait");
  GSTACK_FORWARD(sem_wait, semaphore);
}

int sem_timedwait(sem_t* semaphore, const timespec* deadline) {
  check("sem_timedwait");
  GSTACK_FORWARD(sem_timedwait, semaphore, deadline);
}

int sem_clockwait(sem_t* semaphore, clockid_t clock, const timespec* deadline) {
  check("sem_clockwait");
  GSTACK_FORWARD(sem_clockwait, semaphore, clock, deadline);
}

}  // extern "C"
