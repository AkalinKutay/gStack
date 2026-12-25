#pragma once

// Exhaustive exploration of small multi-threaded programs under a weak memory model.
//
// The lock-free cores of common/buffer take their atomics as the template parameter `Sync`. With
// ModelSync the production source itself runs here: every atomic access becomes an event, and the
// explorer visits all interleavings, all stale values a load may return and all places a store may
// take in the modification order.
//
// Model: C++20 [intro.races] and [atomics.order] for relaxed, acquire, release and acq_rel. Fences
// and seq_cst are not modelled and are rejected. Non-atomic data is checked for races.
//
// Load buffering is left out: a cycle of sequenced-before and reads-from, in which each load reads
// a store that comes after another load of the cycle. The C++ rules allow it even for release
// stores that relaxed loads read; the targets do not. x86-64 never moves a store before an earlier
// load, and Armv8 keeps everything before a store-release in front of it ("po; [Exp & W & L]" in
// bob, herdtools7 aarch64hwreqs.cat). A cycle therefore needs a store without release that another
// thread reads without a happens-before edge: with such an edge a release follows the store, and
// the loads before the store stay in front of that release. Result lists exactly these stores.

#include <atomic>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <new>
#include <set>
#include <string>
#include <type_traits>
#include <vector>

namespace gstack::weak {

// Position of an atomic operation in the source and which of its orders is meant.
struct Site {
  std::string file;
  int line = 0;
  bool failure_order = false;  // of a compare-exchange

  friend auto operator<=>(const Site&, const Site&) = default;
};

// Replaces the memory order at one site; shows whether the explorer notices that it is missing.
struct Mutation {
  Site site;
  std::memory_order order = std::memory_order_relaxed;
};

struct Options {
  const Mutation* mutation = nullptr;
  int spurious_wakeups = 0;         // futex_wait returns this often without a wake-up (signals)
  uint64_t max_states = 5'000'000;  // about 300 MB
};

struct Result {
  uint64_t states = 0;      // distinct execution graphs, prefixes included
  uint64_t executions = 0;  // complete ones
  std::string failure;      // first violation with its trace; empty: none exists
  std::set<uint64_t> outcomes;
  std::map<Site, std::memory_order> sites;
  // Without release, and read by another thread without a happens-before edge from the store to the
  // load: what load buffering needs (see above).
  std::set<Site> unsynchronized_stores;
  std::set<Site> unsynchronized_updates;  // read-modify-writes
};

namespace detail {

enum class Kind : uint8_t {
  plain_read,
  plain_write,
  load,
  store,
  fetch_add,
  fetch_and,
  exchange,
  compare_exchange,
  futex_wait,
  futex_wake
};

struct Operation {
  Kind kind;
  uint8_t object;
  uint8_t bits;  // width of the value
  bool timed;    // futex_wait with a deadline
  std::memory_order order;
  std::memory_order failure_order;
  uint64_t operand;
  uint64_t expected;
  const char* file;
  int line;
};

uint8_t register_object(const uint64_t* initial, bool atomic);
bool in_setup() noexcept;
uint64_t perform(const Operation& operation);

struct ErasedProgram {
  size_t world_bytes = 0;
  std::function<void(void*)> construct;
  std::vector<std::function<void(void*)>> threads;
  std::function<uint64_t(void*)> finish;
};
Result explore(const ErasedProgram& program, const Options& options);

// NOLINTBEGIN(bugprone-sizeof-expression): T may be a pointer, and its own size is meant
template <class T>
uint64_t encode(const T& value) noexcept {
  static_assert(std::is_trivially_copyable_v<T> && sizeof(T) <= sizeof(uint64_t));
  uint64_t bits = 0;
  std::memcpy(&bits, &value, sizeof(T));
  return bits;
}

template <class T>
T decode(uint64_t bits) noexcept {
  T value;
  std::memcpy(&value, &bits, sizeof(T));
  return value;
}

template <class T>
inline constexpr uint8_t kBits = 8 * sizeof(T);
// NOLINTEND(bugprone-sizeof-expression)

}  // namespace detail

// Fails the current execution.
void require(bool condition, const char* what);

// Non-atomic variable. Conflicting accesses without a happens-before edge are reported as a race.
template <class T>
class Plain {
 public:
  Plain() : Plain(T{}) {}
  explicit Plain(T initial)
      : initial_(detail::encode(initial)), object_(detail::register_object(&initial_, false)) {}
  Plain(const Plain&) = delete;
  // NOLINTNEXTLINE(google-explicit-constructor): stands in for a plain T
  operator T() const { return detail::decode<T>(access(detail::Kind::plain_read, 0)); }
  Plain& operator=(T value) {
    access(detail::Kind::plain_write, detail::encode(value));
    return *this;
  }
  Plain& operator=(const Plain& other) { return *this = static_cast<T>(other); }

  // Interface of a ring slot.
  void write(const T& value) { *this = value; }
  void read(T& value) const { value = *this; }
  void wipe() { *this = T{}; }

 private:
  uint64_t access(detail::Kind kind, uint64_t operand) const {
    if (detail::in_setup()) {
      if (kind == detail::Kind::plain_write) {
        initial_ = operand;
      }
      return initial_;
    }
    return detail::perform({kind, object_, 64, false, std::memory_order_relaxed,
                            std::memory_order_relaxed, operand, 0, "", 0});
  }

  mutable uint64_t initial_ = 0;
  uint8_t object_ = 0;
};

template <class T>
class Atomic {
 public:
  explicit Atomic(T initial)
      : initial_(detail::encode(initial)), object_(detail::register_object(&initial_, true)) {}
  Atomic(const Atomic&) = delete;
  Atomic& operator=(const Atomic&) = delete;

  T load(std::memory_order order, const char* file = __builtin_FILE(),
         int line = __builtin_LINE()) const {
    return run(detail::Kind::load, 0, 0, order, order, file, line);
  }
  void store(T value, std::memory_order order, const char* file = __builtin_FILE(),
             int line = __builtin_LINE()) {
    run(detail::Kind::store, detail::encode(value), 0, order, order, file, line);
  }
  T exchange(T value, std::memory_order order, const char* file = __builtin_FILE(),
             int line = __builtin_LINE()) {
    return run(detail::Kind::exchange, detail::encode(value), 0, order, order, file, line);
  }
  T fetch_add(T value, std::memory_order order, const char* file = __builtin_FILE(),
              int line = __builtin_LINE()) {
    return run(detail::Kind::fetch_add, detail::encode(value), 0, order, order, file, line);
  }
  T fetch_sub(T value, std::memory_order order, const char* file = __builtin_FILE(),
              int line = __builtin_LINE()) {
    return run(detail::Kind::fetch_add, uint64_t{0} - detail::encode(value), 0, order, order, file,
               line);
  }
  T fetch_and(T value, std::memory_order order, const char* file = __builtin_FILE(),
              int line = __builtin_LINE()) {
    return run(detail::Kind::fetch_and, detail::encode(value), 0, order, order, file, line);
  }
  // Never fails spuriously: such a failure only repeats the caller's loop with the same value.
  bool compare_exchange_weak(T& expected, T desired, std::memory_order success,
                             std::memory_order failure, const char* file = __builtin_FILE(),
                             int line = __builtin_LINE()) {
    const T found = run(detail::Kind::compare_exchange, detail::encode(desired),
                        detail::encode(expected), success, failure, file, line);
    const bool equal = found == expected;
    expected = found;
    return equal;
  }

  uint8_t object() const noexcept { return object_; }

 private:
  T run(detail::Kind kind, uint64_t operand, uint64_t expected, std::memory_order order,
        std::memory_order failure_order, const char* file, int line) const {
    return detail::decode<T>(detail::perform({kind, object_, detail::kBits<T>, false, order,
                                              failure_order, operand, expected, file, line}));
  }

  uint64_t initial_ = 0;
  uint8_t object_ = 0;
};

// The kernel side follows futex(2): "blocking via a futex is an atomic compare-and-block
// operation", totally ordered with the other futex operations on the word. A wake-up itself orders
// nothing.
struct ModelSync {
  template <class T>
  using Atomic = weak::Atomic<T>;
  template <class T>
  using Plain = weak::Plain<T>;
  template <class T>
  using Slot = weak::Plain<T>;

  static void prefetch_for_write(const void*) noexcept {}
  static void futex_wake_all(Atomic<uint64_t>& word) {
    detail::perform({detail::Kind::futex_wake, word.object(), 64, false, std::memory_order_relaxed,
                     std::memory_order_relaxed, 0, 0, "", 0});
  }
  // The futex is the upper half of the word.
  static bool futex_wait(Atomic<uint64_t>& word, uint32_t expected, const int64_t* deadline_ns) {
    return detail::perform({detail::Kind::futex_wait, word.object(), 64, deadline_ns != nullptr,
                            std::memory_order_relaxed, std::memory_order_relaxed, 0, expected, "",
                            0}) != 0;
  }
};

// World holds the shared objects. Its constructor runs before the threads start. `finish` runs
// after all threads ended and returns the outcome of the execution. Threads must be deterministic
// apart from the values they read, and hold no objects with destructors: they are abandoned and
// replayed.
template <class World>
struct Program {
  std::vector<void (*)(World&)> threads;
  uint64_t (*finish)(World&) = [](World&) -> uint64_t { return 0; };
};

template <class World>
Result explore(const Program<World>& program, const Options& options = {}) {
  static_assert(std::is_trivially_destructible_v<World>);
  detail::ErasedProgram erased;
  erased.world_bytes = sizeof(World);
  erased.construct = [](void* memory) { new (memory) World; };
  for (auto* thread : program.threads) {
    erased.threads.emplace_back([thread](void* world) { thread(*static_cast<World*>(world)); });
  }
  erased.finish = [finish = program.finish](void* world) {
    return finish(*static_cast<World*>(world));
  };
  return detail::explore(erased, options);
}

}  // namespace gstack::weak
