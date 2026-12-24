#include "common/trace/dump_file.h"

#include <unistd.h>

#include <bit>
#include <cerrno>
#include <ctime>
#include <limits>
#include <type_traits>
#include <utility>

#include "common/arch/arch.h"

namespace gstack::trace::detail {
namespace {

static_assert(std::endian::native == std::endian::little);

int64_t clock_ns(clockid_t clock) noexcept {
  timespec now{};
  clock_gettime(clock, &now);
  return int64_t{now.tv_sec} * 1'000'000'000 + now.tv_nsec;
}

}  // namespace

ClockPoint ClockPoint::now() noexcept {
  return {arch::ticks(), clock_ns(CLOCK_MONOTONIC), clock_ns(CLOCK_REALTIME)};
}

int64_t ClockPoint::to_mono_ns(uint64_t at_ticks) const noexcept {
  return at_ticks <= ticks ? mono_ns - arch::ticks_to_ns(ticks - at_ticks)
                           : mono_ns + arch::ticks_to_ns(at_ticks - ticks);
}

DumpFile::DumpFile(std::string path)
    : path_(std::move(path)),
      partial_path_(path_ + ".partial"),
      file_(std::fopen(partial_path_.c_str(), "wbe")) {
  if (file_ == nullptr) {
    error_ = errno;
  }
}

DumpFile::~DumpFile() {
  if (file_ != nullptr) {
    std::fclose(file_);
    unlink(partial_path_.c_str());
  }
}

void DumpFile::header(const ClockPoint& clock, uint64_t trigger_ticks, std::string_view reason,
                      std::span<const std::string> names, uint32_t threads) {
  put_bytes("GSTRACE1", 8);
  put(clock.to_mono_ns(trigger_ticks));
  put(clock.unix_ns - clock.mono_ns);
  put(static_cast<uint32_t>(getpid()));
  put(static_cast<uint32_t>(names.size()));
  put(threads);
  put_text(reason);
  for (const std::string& name : names) {
    put_text(name);
  }
}

void DumpFile::thread(uint32_t tid, std::string_view name, std::span<const Event> events,
                      const ClockPoint& clock) {
  put(tid);
  put_text(name);
  put(uint64_t{events.size()});
  for (auto event = events.rbegin(); event != events.rend(); ++event) {
    put(clock.to_mono_ns(event->ticks));
    put(event->slot);
    put(event->arg);
    put(event->id);
    put(uint16_t{event->phase});
  }
}

int DumpFile::finish() noexcept {
  if (file_ == nullptr) {
    return error_;
  }
  if (std::fclose(std::exchange(file_, nullptr)) != 0 && error_ == 0) {
    error_ = errno;
  }
  if (error_ == 0 && std::rename(partial_path_.c_str(), path_.c_str()) != 0) {
    error_ = errno;
  }
  if (error_ != 0) {
    unlink(partial_path_.c_str());
  }
  return error_;
}

template <class T>
void DumpFile::put(T value) noexcept {
  static_assert(std::is_integral_v<T>);
  put_bytes(&value, sizeof(value));
}

void DumpFile::put_text(std::string_view text) noexcept {
  text = text.substr(0, std::numeric_limits<uint16_t>::max());
  put(static_cast<uint16_t>(text.size()));
  put_bytes(text.data(), text.size());
}

void DumpFile::put_bytes(const void* data, size_t size) noexcept {
  if (error_ == 0 && std::fwrite(data, 1, size, file_) != size) {
    error_ = errno;
  }
}

}  // namespace gstack::trace::detail
