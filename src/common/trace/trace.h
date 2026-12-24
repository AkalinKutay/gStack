#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "common/arch/arch.h"
#include "common/result.h"
#include "common/rt/rt_path.h"
#include "common/rt/thread.h"
#include "common/trace/detail/event_ring.h"

// Flight recorder (platform.md 4.6): every thread writes its events to a ring of its own, and
// trigger() lets the "trace" thread save the last moments of all rings to a file.
// scripts/dev/trace2perfetto.py turns the file into JSON for ui.perfetto.dev.
namespace gstack {
class ConfigNode;
}  // namespace gstack

namespace gstack::trace {

enum class Phase : uint8_t { begin, end, instant };

struct EventId {
  uint16_t v;
};

inline constexpr uint32_t kMaxRingMib = 1024;

struct Config {
  std::string dir;  // must exist; empty: no tracing
  uint32_t ring_mib = 16;
  uint32_t dump_ms = 200;  // how much time before the trigger goes to the file
  uint32_t min_dump_interval_s = 10;
};

// The keys of the section `trace`: dir, ring_mib, dump_ms, min_dump_interval_s. The values in
// config are the defaults.
void bind(ConfigNode& node, Config& config);

// Starts the thread that writes the files. Every rt::Thread that starts later gets a ring; other
// threads have none and record nothing.
Result<void> init(const Config& config, const rt::ThreadSpec& writer);

// Serves what was triggered before the call and ends the thread; later triggers are ignored.
// Without effect if it does not run. The end of the process does it as well.
void shutdown() noexcept;

// Start-up only. The same name gives the same id.
EventId event(std::string_view name);

namespace detail {
using Ring = EventRing<gstack::detail::StdSync>;
// nullptr: tracing is off for this thread. __thread: for a thread_local variable g++ 11 calls an
// initialization function on every access, constinit or not.
extern __thread Ring* ring;
}  // namespace detail

// slot: slot_index() of common/time/slot_point.h.
GSTACK_RT inline void emit(EventId id, Phase phase, uint32_t slot, uint32_t arg = 0) noexcept {
  if (detail::Ring* const ring = detail::ring; ring != nullptr) {
    ring->write(arch::ticks(), detail::Ring::pack_header(id.v, static_cast<uint8_t>(phase), slot),
                arg);
  }
}

// Asks for a file with the events up to now. Ignored if the last file is younger than the minimum
// interval. The first of several triggers counts. reason: a string literal; it becomes part of the
// file name. Safe in a signal handler.
GSTACK_RT void trigger(const char* reason) noexcept;

// Like trigger(), but regardless of the interval, and returns when the file is complete; false:
// not within the time. For the handler of fatal errors, not for the real-time path.
bool dump_and_wait(const char* reason, int64_t timeout_ns) noexcept;

// A begin and end pair around a block.
class [[nodiscard]] Scope {
 public:
  GSTACK_RT Scope(EventId id, uint32_t slot) noexcept : id_(id), slot_(slot) {
    emit(id_, Phase::begin, slot_);
  }
  Scope(const Scope&) = delete;
  Scope& operator=(const Scope&) = delete;
  GSTACK_RT ~Scope() { emit(id_, Phase::end, slot_); }

 private:
  EventId id_;
  uint32_t slot_;
};

}  // namespace gstack::trace
