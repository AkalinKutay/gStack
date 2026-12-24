#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "common/log/detail/record.h"
#include "common/log/level.h"
#include "common/result.h"
#include "common/rt/rt_path.h"
#include "common/rt/thread.h"
#include "common/time/slot_point.h"

// Messages of all threads (platform.md 4.4). The calling thread copies the arguments into a ring of
// its own; the "log" thread formats and writes. A message that finds the ring full is dropped and
// counted in the metric log_dropped{thread}.
//
//   GSTACK_LOG(phy, warn, "late slot={} margin_us={}", slot, margin);
//
// Module and level are the names of the enumerators. Arguments are numbers, bool, enums (printed as
// their number) and std::string_view, which is cut with "..." where the record ends. Format errors,
// other types and arguments of more than 128 bytes do not compile. A width or precision that is an
// argument is only checked by the log thread, which then writes the format instead of the message.
// Arguments are not evaluated if the level is off.
#define GSTACK_LOG(module, level, format, ...)                                                 \
  do {                                                                                         \
    if constexpr (::gstack::log::detail::compiled(::gstack::log::Module::module,               \
                                                  ::gstack::log::Level::level)) {              \
      if (::gstack::log::detail::enabled(::gstack::log::Module::module,                        \
                                         ::gstack::log::Level::level)) {                       \
        using GstackLogMessage = decltype(::gstack::log::detail::message_of(__VA_ARGS__));     \
        static constexpr ::gstack::log::detail::Site gstack_log_site = GstackLogMessage::site( \
            ::gstack::log::Module::module, ::gstack::log::Level::level, format, format);       \
        GstackLogMessage::write(gstack_log_site __VA_OPT__(, ) __VA_ARGS__);                   \
      }                                                                                        \
    }                                                                                          \
  } while (false)

namespace gstack {
class ConfigNode;
}  // namespace gstack

namespace gstack::log {

struct Config {
  std::string path;                            // empty: no file
  uint64_t rotate_bytes = uint64_t{64} << 20;  // a file that would exceed this is renamed; 0: never
  uint32_t keep_files = 8;  // renamed files that stay: path.1 (newest) ... path.<keep_files>
  bool console = true;      // stderr, as long as somebody reads it
  std::array<Level, detail::kModules> levels = detail::all_modules(Level::info);
};

// The keys of the section `log`: path, rotate_mib, keep_files, console, level and levels, a section
// with the modules that have a level of their own. The values in config are the defaults, except
// for the levels: info.
void bind(ConfigNode& node, Config& config);

// Starts the log thread, gives the calling thread a ring and registers the handler of fatal errors:
// GSTACK_ASSERT then writes all pending messages and a trace file before the process aborts. Call
// it before metrics::start(), trace::init() and other threads; each later rt::Thread gets its ring
// by itself.
Result<void> init(const Config& config, const rt::ThreadSpec& writer);

// Gives the calling thread a ring; without effect if it has one. rt::Thread calls it. Threads
// without a ring lose their messages, counted in log_dropped{unattached}.
void attach_thread(std::string_view name);

GSTACK_RT void set_level(Module module, Level level) noexcept;

// Slot shown with the later messages of the calling thread.
GSTACK_RT void set_slot(SlotPoint slot) noexcept;

// Writes everything that was logged before the call and ends the log thread. Without effect if it
// does not run. The end of the process does it as well.
void shutdown() noexcept;

namespace detail {
// A finished text of any length that is never dropped. Allocates and locks: not for the real-time
// path.
void submit(Module module, Level level, std::string text);
}  // namespace detail

}  // namespace gstack::log
