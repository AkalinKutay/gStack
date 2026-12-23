#pragma once

// Observes and replaces the system calls of common/buffer. The linker sends every call of these
// functions in the test program through here (--wrap in CMakeLists.txt); without an observer they
// go straight to the C library.

#include <cstddef>
#include <functional>
#include <vector>

namespace gstack::test {

// Called in the thread that makes the call, right before it. Set before other threads start.
struct FutexObserver {
  std::function<void()> on_wake;
  // true: the call is not made and reports that the deadline has passed.
  std::function<bool()> on_wait;
};

class [[nodiscard]] ObserveFutex {
 public:
  explicit ObserveFutex(FutexObserver observer);
  ObserveFutex(const ObserveFutex&) = delete;
  ObserveFutex& operator=(const ObserveFutex&) = delete;
  ~ObserveFutex();

 private:
  FutexObserver observer_;
};

struct MemoryCall {
  enum class Kind { map, unmap, lock, advise } kind;
  void* address;
  size_t bytes;
  int argument;  // flags of mmap, advice of madvise
};

// Records the memory calls that the constructing thread makes during its life.
class [[nodiscard]] RecordMemory {
 public:
  struct System {
    bool huge_pages = true;  // false: mmap with MAP_HUGETLB fails
    bool lock = true;        // false: mlock fails
    // Large mappings start one page behind a 2 MB boundary; Linux 6.8 puts them on one.
    bool misaligned = false;
  };
  explicit RecordMemory(System system);
  RecordMemory(const RecordMemory&) = delete;
  RecordMemory& operator=(const RecordMemory&) = delete;
  ~RecordMemory();

  const System system;
  std::vector<MemoryCall> calls;
};

}  // namespace gstack::test
