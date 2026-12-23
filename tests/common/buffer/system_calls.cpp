#include "tests/common/buffer/system_calls.h"

#include <linux/futex.h>
#include <sys/mman.h>
#include <sys/syscall.h>

#include <array>
#include <atomic>
#include <cerrno>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace gstack::test {
namespace {

std::atomic<const FutexObserver*> futex_observer{nullptr};
constinit thread_local RecordMemory* recorder = nullptr;

void record(MemoryCall::Kind kind, void* address, size_t bytes, int argument) {
  if (recorder != nullptr) {
    recorder->calls.push_back({kind, address, bytes, argument});
  }
}

}  // namespace

ObserveFutex::ObserveFutex(FutexObserver observer) : observer_(std::move(observer)) {
  futex_observer.store(&observer_, std::memory_order_release);
}
ObserveFutex::~ObserveFutex() { futex_observer.store(nullptr, std::memory_order_release); }

RecordMemory::RecordMemory(System behavior) : system(behavior) {
  calls.reserve(64);  // the allocator may map memory itself
  recorder = this;
}
RecordMemory::~RecordMemory() { recorder = nullptr; }

}  // namespace gstack::test

// The names are fixed by the --wrap option of the linker.
// NOLINTBEGIN(bugprone-reserved-identifier)
extern "C" {

long __real_syscall(long number, ...);
void* __real_mmap(void* address, size_t bytes, int protection, int flags, int file, off_t offset);
int __real_munmap(void* address, size_t bytes);
int __real_mlock(const void* address, size_t bytes);
int __real_madvise(void* address, size_t bytes, int advice);

[[gnu::used]] long __wrap_syscall(long number, ...) {
  std::array<long, 6> a{};
  va_list list;
  va_start(list, number);
  for (long& argument : a) {
    argument = va_arg(list, long);
  }
  va_end(list);
  const gstack::test::FutexObserver* const observer =
      gstack::test::futex_observer.load(std::memory_order_acquire);
  if (number == SYS_futex && observer != nullptr) {
    const long operation = a[1] & FUTEX_CMD_MASK;
    if (operation == FUTEX_WAKE && observer->on_wake) {
      observer->on_wake();
    }
    if (operation == FUTEX_WAIT_BITSET && observer->on_wait && observer->on_wait()) {
      errno = ETIMEDOUT;
      return -1;
    }
  }
  return __real_syscall(number, a[0], a[1], a[2], a[3], a[4], a[5]);
}

[[gnu::used]] void* __wrap_mmap(void* address, size_t bytes, int protection, int flags, int file,
                                off_t offset) {
  using gstack::test::recorder;
  if (recorder != nullptr && !recorder->system.huge_pages && (flags & MAP_HUGETLB) != 0) {
    errno = ENOMEM;
    return MAP_FAILED;
  }
  constexpr size_t kBoundary = size_t{2} << 20;
  constexpr size_t kPage = 4096;
  if (recorder != nullptr && recorder->system.misaligned && bytes >= kBoundary) {
    // Finds room, then maps again at the chosen place inside it.
    const size_t room = bytes + kBoundary + kPage;
    void* const free = __real_mmap(nullptr, room, protection, flags, file, offset);
    if (free == MAP_FAILED) {
      return free;
    }
    __real_munmap(free, room);
    const auto start = reinterpret_cast<uintptr_t>(free);
    address = static_cast<std::byte*>(free) +
              ((start + kBoundary - 1) / kBoundary * kBoundary + kPage - start);
    flags |= MAP_FIXED;
  }
  void* const mapped = __real_mmap(address, bytes, protection, flags, file, offset);
  if (mapped != MAP_FAILED) {
    gstack::test::record(gstack::test::MemoryCall::Kind::map, mapped, bytes, flags);
  }
  return mapped;
}

[[gnu::used]] int __wrap_munmap(void* address, size_t bytes) {
  gstack::test::record(gstack::test::MemoryCall::Kind::unmap, address, bytes, 0);
  return __real_munmap(address, bytes);
}

[[gnu::used]] int __wrap_mlock(void* address, size_t bytes) {
  using gstack::test::recorder;
  gstack::test::record(gstack::test::MemoryCall::Kind::lock, address, bytes, 0);
  if (recorder != nullptr && !recorder->system.lock) {
    errno = ENOMEM;
    return -1;
  }
  return __real_mlock(address, bytes);
}

[[gnu::used]] int __wrap_madvise(void* address, size_t bytes, int advice) {
  gstack::test::record(gstack::test::MemoryCall::Kind::advise, address, bytes, advice);
  return __real_madvise(address, bytes, advice);
}

}  // extern "C"
// NOLINTEND(bugprone-reserved-identifier)
