#pragma once

#include <cstdint>
#include <cstdio>
#include <memory>
#include <span>
#include <string>
#include <string_view>

#include "common/trace/trace.h"

namespace gstack::trace::detail {

// Clocks read at the same moment.
struct ClockPoint {
  uint64_t ticks;
  int64_t mono_ns, unix_ns;

  static ClockPoint now() noexcept;
  int64_t to_mono_ns(uint64_t at_ticks) const noexcept;  // at_ticks: before or after this point
};

// Writes a file that trace2perfetto.py reads. Little-endian, without padding:
//   header:     "GSTRACE1", int64 trigger time, int64 Unix time minus CLOCK_MONOTONIC,
//               uint32 process id, uint32 event names, uint32 threads, text reason
//   event name: text; the position is the id
//   thread:     uint32 thread id, text name, uint64 events, then the events, oldest first:
//               int64 time, uint32 slot, uint32 arg, uint16 name, uint16 phase
//   text:       uint16 length and the bytes
// Times are nanoseconds of CLOCK_MONOTONIC. Errors are kept until finish().
class DumpFile {
 public:
  // The file gets its name in finish(), so that nobody takes an incomplete one.
  explicit DumpFile(std::string path);
  DumpFile(const DumpFile&) = delete;
  DumpFile& operator=(const DumpFile&) = delete;
  ~DumpFile();

  void header(const ClockPoint& clock, uint64_t trigger_ticks, std::string_view reason,
              std::span<const std::string> names, uint32_t threads);
  // events: newest first, as EventRing returns them.
  void thread(uint32_t tid, std::string_view name, std::span<const Event> events,
              const ClockPoint& clock);

  // 0 or an error number.
  int finish() noexcept;

 private:
  template <class T>
  void put(T value) noexcept;
  void put_text(std::string_view text) noexcept;
  void put_bytes(const void* data, size_t size) noexcept;

  std::string path_, partial_path_;
  std::FILE* file_;
  int error_ = 0;
};

}  // namespace gstack::trace::detail
