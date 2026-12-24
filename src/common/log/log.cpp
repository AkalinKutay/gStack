#include "common/log/log.h"

#include <fmt/core.h>
#include <pthread.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <ctime>
#include <exception>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

#include "common/arch/arch.h"
#include "common/buffer/notifier.h"
#include "common/buffer/spsc_ring.h"
#include "common/log/console.h"
#include "common/log/detail/ring_end.h"
#include "common/log/file_sink.h"
#include "common/metrics/metrics.h"
#include "common/rt/guard.h"
#include "common/trace/trace.h"

namespace gstack::log {
namespace {

using detail::kNoSlot;
using detail::Record;

constexpr int64_t kNsPerSecond = 1'000'000'000;
// The callers never wake the log thread, that would be a system call. A ring holds one period at
// 100 000 messages per second.
constexpr int64_t kPeriodNs = 10'000'000;
constexpr size_t kRingRecords = 1024;
// The process is about to abort and must not hang instead, e.g. on a dead disk.
constexpr int64_t kFatalFlushNs = 2 * kNsPerSecond;
constexpr int64_t kFatalDumpNs = 3 * kNsPerSecond;
constexpr int64_t kFatalEndNs = kFatalFlushNs + kFatalDumpNs + kNsPerSecond;
// How long the last lines wait for the reader of the console, each time it is not ready.
constexpr int kConsoleEndMs = 100;

struct ThreadRing {
  explicit ThreadRing(std::string_view thread)
      : name(thread), dropped(metrics::counter("log_dropped", thread)) {}

  std::string name;
  metrics::Counter& dropped;
  // For the note in the log: another thread of this name may share the counter.
  std::atomic<uint64_t> lost{0};
  uint64_t lost_noted = 0;  // log thread only
  SpscRing<Record, kRingRecords> records;
  detail::RingEnd<gstack::detail::StdSync> end;
};

struct Text {
  uint64_t ticks;
  uint32_t slot;
  Module module;
  Level level;
  std::string text;
};

// Never destroyed: threads may log until the process is gone.
struct Registry {
  std::mutex mutex;
  std::vector<std::unique_ptr<ThreadRing>> rings;  // the log thread removes closed ones
  std::vector<Text> texts;

  static Registry& instance() {
    static Registry& registry = *new Registry;
    return registry;
  }
};

constinit thread_local ThreadRing* own_ring = nullptr;
constinit thread_local uint32_t own_slot = kNoSlot;
constinit thread_local bool is_writer = false;
constinit std::atomic<metrics::Counter*> dropped_unattached{nullptr};

// Hands the ring over to the log thread when the thread ends.
class Attachment {
 public:
  Attachment() = default;
  Attachment(const Attachment&) = delete;
  Attachment& operator=(const Attachment&) = delete;
  ~Attachment() {
    if (own_ring != nullptr) {
      std::exchange(own_ring, nullptr)->end.set();
    }
  }
  void attach(ThreadRing* ring) noexcept { own_ring = ring; }
};
thread_local Attachment attachment;

int64_t clock_ns(clockid_t clock) noexcept {
  timespec now{};
  clock_gettime(clock, &now);
  return int64_t{now.tv_sec} * kNsPerSecond + now.tv_nsec;
}

// What to_chars() needs for any uint32_t or line number
using Digits = std::array<char, 11>;

template <class T>
std::string_view decimal(T value, Digits& digits) noexcept {
  const char* const end = std::to_chars(digits.data(), digits.data() + digits.size(), value).ptr;
  return {digits.data(), static_cast<size_t>(end - digits.data())};
}

// Writes the fixed part of a line: "2026-12-23T11:40:22.123456 [slot 512.7] [PHY] [W] ".
class LineFormat {
 public:
  void prefix(int64_t unix_ns, uint32_t slot, Module module, Level level, std::string& out) {
    constexpr std::array<std::string_view, detail::kModules> kModuleNames = {
        "COMMON", "RADIO", "PHY", "MAC", "RLC", "PDCP", "RRC", "NGAP", "GNB", "CORE"};
    constexpr std::string_view kLevelNames = "TDIWEF";

    const time_t second = unix_ns / kNsPerSecond;
    if (second != second_) {
      tm local{};
      localtime_r(&second, &local);
      std::strftime(date_.data(), date_.size(), "%Y-%m-%dT%H:%M:%S", &local);
      second_ = second;
    }
    Digits digits;
    const std::string_view micros =
        decimal(static_cast<uint32_t>(unix_ns % kNsPerSecond / 1000), digits);
    out.append(date_.data()).append(1, '.').append(6 - micros.size(), '0').append(micros);
    out.append(" [slot ");
    if (slot == kNoSlot) {
      out.push_back('-');
    } else {
      const SlotPoint point = slot_point(slot);
      out.append(decimal(point.sfn, digits)).push_back('.');
      out.append(decimal(point.slot, digits));
    }
    out.append("] [").append(kModuleNames[static_cast<size_t>(module)]).append("] [");
    out.append(1, kLevelNames[static_cast<size_t>(level)]).append("] ");
  }

 private:
  time_t second_ = -1;
  std::array<char, 32> date_{};
};

// A text from outside must not be able to add lines of its own.
void append_one_line(std::string_view text, std::string& out) {
  constexpr std::string_view kHex = "0123456789abcdef";
  for (const char c : text) {
    const auto code = static_cast<unsigned char>(c);
    if (code < 0x20 || code == 0x7f) {
      out.append("\\x").append(1, kHex[code >> 4]).append(1, kHex[code & 15]);
    } else {
      out.push_back(c);
    }
  }
}

// Filled by the thread that failed.
struct FatalError {
  const char* file;
  int line;
  const char* what;
  uint64_t ticks;
  uint32_t slot;
  std::array<char, 16> thread;
};

class LogThread {
 public:
  explicit LogThread(const Config& config) : config_(config) {}

  std::optional<Error> open() {
    if (!config_.path.empty()) {
      if (Result<void> r = file_.open(config_.path, config_.rotate_bytes, config_.keep_files); !r) {
        return r.error();
      }
    }
    return std::nullopt;
  }

  std::optional<Error> start(const rt::ThreadSpec& spec) {
    Result<rt::Thread> thread = rt::Thread::start(
        spec,
        [](void* self, const std::atomic<bool>& stop) noexcept {
          static_cast<LogThread*>(self)->run(stop);
        },
        this);
    if (!thread) {
      return thread.error();
    }
    thread_.emplace(std::move(thread).value());
    return std::nullopt;
  }

  void stop() noexcept {
    thread_->request_stop();
    wake_.notify();
    thread_->join();
  }

  // Called once, by the thread that failed. true: its message and all earlier ones are in the file.
  bool write_fatal(const FatalError& error, int64_t timeout_ns) noexcept {
    const uint32_t seen = fatal_done_.prepare();
    // release: the log thread reads *error.
    fatal_.store(&error, std::memory_order_release);
    wake_.notify();
    return fatal_done_.wait_until(seen, clock_ns(CLOCK_MONOTONIC) + timeout_ns);
  }

 private:
  struct Source {
    ThreadRing* ring;
    bool ended;
  };
  void run(const std::atomic<bool>& stop);
  void pass(bool last);
  void collect();
  void write_until(uint64_t end_ticks);
  static std::string message(const Record& record);
  void note_losses();
  void write_line(uint64_t ticks, uint32_t slot, Module module, Level level, std::string_view text);
  void write_fatal_line(const FatalError& error);

  Config config_;
  detail::FileSink file_;
  detail::Console console_;
  LineFormat line_format_;

  std::vector<Source> sources_;
  std::vector<Record> records_;  // collected, not yet written
  std::vector<Text> texts_;
  std::string line_;
  uint64_t now_ticks_ = 0;  // the same moment on both clocks
  int64_t now_ns_ = 0;

  Notifier wake_{0};
  std::atomic<const FatalError*> fatal_{nullptr};
  Notifier fatal_done_{0};
  std::optional<rt::Thread> thread_;
};

void LogThread::run(const std::atomic<bool>& stop) {
  is_writer = true;
  while (true) {
    const uint32_t seen = wake_.prepare();
    const FatalError* const fatal = fatal_.load(std::memory_order_acquire);
    const bool last = fatal != nullptr || stop.load(std::memory_order_acquire);
    pass(last);
    if (fatal != nullptr) {
      write_fatal_line(*fatal);
      console_.flush();
      fatal_done_.notify();
      return;  // the process ends
    }
    // After the file, which must not depend on the reader of the console.
    console_.flush(last ? kConsoleEndMs : 0);
    if (last) {
      return;
    }
    wake_.wait_until(seen, clock_ns(CLOCK_MONOTONIC) + kPeriodNs);
  }
}

// Messages carry the time of the call, and the threads' rings are read one after the other. What is
// younger than the start of the pass waits for the next one: an older message of a ring that was
// already read may still come. So the file is in the order of the calls, except around a thread
// that was interrupted inside GSTACK_LOG.
void LogThread::pass(bool last) {
  now_ticks_ = arch::ticks();
  now_ns_ = clock_ns(CLOCK_REALTIME);
  collect();
  write_until(last ? UINT64_MAX : now_ticks_);
  note_losses();
  if (std::any_of(sources_.begin(), sources_.end(), [](const Source& s) { return s.ended; })) {
    Registry& registry = Registry::instance();
    const std::lock_guard lock(registry.mutex);
    std::erase_if(registry.rings, [this](const std::unique_ptr<ThreadRing>& ring) {
      return std::any_of(sources_.begin(), sources_.end(),
                         [&](const Source& s) { return s.ended && s.ring == ring.get(); });
    });
  }
  file_.flush();
}

void LogThread::collect() {
  sources_.clear();
  {
    Registry& registry = Registry::instance();
    const std::lock_guard lock(registry.mutex);
    for (const std::unique_ptr<ThreadRing>& ring : registry.rings) {
      sources_.push_back({ring.get(), false});
    }
    std::move(registry.texts.begin(), registry.texts.end(), std::back_inserter(texts_));
    registry.texts.clear();
  }
  for (Source& source : sources_) {
    source.ended = source.ring->end.drain<Record>(
        source.ring->records, [this](const Record& record) { records_.push_back(record); });
  }
}

void LogThread::write_until(uint64_t end_ticks) {
  const auto older = [](const auto& a, const auto& b) { return a.ticks < b.ticks; };
  std::stable_sort(records_.begin(), records_.end(), older);
  std::stable_sort(texts_.begin(), texts_.end(), older);
  auto record = records_.begin();
  auto text = texts_.begin();
  while (true) {
    const bool have_record = record != records_.end() && record->ticks < end_ticks;
    const bool have_text = text != texts_.end() && text->ticks < end_ticks;
    if (have_record && (!have_text || record->ticks <= text->ticks)) {
      write_line(record->ticks, record->slot, record->site->module, record->site->level,
                 message(*record));
      ++record;
    } else if (have_text) {
      write_line(text->ticks, text->slot, text->module, text->level, text->text);
      ++text;
    } else {
      break;
    }
  }
  records_.erase(records_.begin(), record);
  texts_.erase(texts_.begin(), text);
}

// The format string is checked while compiling, but a width or precision that is an argument is
// not. One bad message must not end the process.
std::string LogThread::message(const Record& record) {
  try {
    return record.site->text(record);
  } catch (const std::exception& e) {
    return fmt::format("log message without its arguments error=\"{}\" format=\"{}\"", e.what(),
                       record.site->format);
  }
}

// The gap must be visible to whoever reads the file.
void LogThread::note_losses() {
  for (const Source& source : sources_) {
    const uint64_t lost = source.ring->lost.load(std::memory_order_relaxed);
    if (lost != source.ring->lost_noted) {
      write_line(now_ticks_, kNoSlot, Module::common, Level::warn,
                 fmt::format("log messages dropped thread={} count={}", source.ring->name,
                             lost - source.ring->lost_noted));
      source.ring->lost_noted = lost;
    }
  }
}

void LogThread::write_line(uint64_t ticks, uint32_t slot, Module module, Level level,
                           std::string_view text) {
  const int64_t age_ns = ticks <= now_ticks_ ? arch::ticks_to_ns(now_ticks_ - ticks)
                                             : -arch::ticks_to_ns(ticks - now_ticks_);
  line_.clear();
  line_format_.prefix(now_ns_ - age_ns, slot, module, level, line_);
  append_one_line(text, line_);
  line_.push_back('\n');
  if (!config_.path.empty()) {
    file_.append(line_);
  }
  if (config_.console) {
    console_.append(line_);
  }
}

void LogThread::write_fatal_line(const FatalError& error) {
  config_.console = false;  // on_fatal() has written it to stderr
  write_line(error.ticks, error.slot, Module::common, Level::fatal,
             fmt::format("fatal thread={} at={}:{} what={}", error.thread.data(), error.file,
                         error.line, error.what));
  if (!config_.path.empty()) {
    file_.flush();
    file_.sync();
  }
}

std::mutex lifecycle;
std::unique_ptr<LogThread> log_thread;
// For on_fatal(), which must not take the mutex.
constinit std::atomic<LogThread*> log_thread_running{nullptr};
constinit std::atomic<bool> fatal_entered{false};

// A main() that returns without shutdown(), for example after a failed start, must not wait for the
// thread forever, and its last messages matter most.
struct AtExit {
  AtExit() = default;
  AtExit(const AtExit&) = delete;
  AtExit& operator=(const AtExit&) = delete;
  ~AtExit() { shutdown(); }
};
const AtExit at_exit;  // destroyed before what is above

// The thread that failed ends the process when its message and its trace file are complete.
void wait_for_the_end() noexcept {
  timespec left{.tv_sec = kFatalEndNs / kNsPerSecond, .tv_nsec = 0};
  while (nanosleep(&left, &left) != 0 && errno == EINTR) {
  }
}

// Runs in the thread that failed; the caller aborts afterwards.
void on_fatal(const char* file, int line, const char* what) noexcept {
  const rt::RtExemption exemption;  // the real-time rules end with the process
  // First, and always: whatever is broken may break the log thread as well, and the heap.
  std::array<char, 1024> text{};
  size_t size = 0;
  Digits digits;
  for (const std::string_view part :
       {std::string_view(file), std::string_view(":"), decimal(line, digits),
        std::string_view(": fatal: "), std::string_view(what)}) {
    size += part.copy(text.data() + size, text.size() - 1 - size);
  }
  text[size++] = '\n';
  detail::write_stderr({text.data(), size});

  // seq_cst, together with the next load: see shutdown().
  if (fatal_entered.exchange(true, std::memory_order_seq_cst)) {
    // Another thread failed first. A second round would leave a second trace file, cut off by the
    // abort of the first.
    wait_for_the_end();
    return;
  }

  FatalError error{file, line, what, arch::ticks(), own_slot, {}};
  pthread_getname_np(pthread_self(), error.thread.data(), error.thread.size());
  LogThread* const running = log_thread_running.load(std::memory_order_seq_cst);
  if (running != nullptr && !is_writer && !running->write_fatal(error, kFatalFlushNs)) {
    detail::write_stderr(
        "error: log: the last messages are lost, the log thread does not answer\n");
  }
  trace::dump_and_wait("fatal", kFatalDumpNs);
}

}  // namespace

void detail::push(Record& record) noexcept {
  ThreadRing* const ring = own_ring;
  if (ring == nullptr) {
    metrics::Counter* const dropped = dropped_unattached.load(std::memory_order_acquire);
    if (dropped != nullptr) {
      dropped->add();
    }
    return;
  }
  record.ticks = arch::ticks();
  record.slot = own_slot;
  if (!ring->records.try_push(record)) {
    ring->dropped.add();
    // relaxed: only this thread writes it, and the value orders nothing.
    ring->lost.store(ring->lost.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
  }
}

void detail::submit(Module module, Level level, std::string text) {
  if (!enabled(module, level)) {
    return;
  }
  Registry& registry = Registry::instance();
  const std::lock_guard lock(registry.mutex);
  registry.texts.push_back({arch::ticks(), own_slot, module, level, std::move(text)});
}

Result<void> init(const Config& config, const rt::ThreadSpec& writer) {
  const std::lock_guard lock(lifecycle);
  if (log_thread != nullptr) {
    return Error{Errc::invalid_state, "log: already started"};
  }
  for (size_t i = 0; i < detail::kModules; ++i) {
    set_level(static_cast<Module>(i), config.levels[i]);
  }
  dropped_unattached.store(&metrics::counter("log_dropped", "unattached"),
                           std::memory_order_release);
  detail::occupy_closed_stderr();  // before the log file is opened
  auto created = std::make_unique<LogThread>(config);
  std::optional<Error> error = created->open();
  if (!error) {
    error = created->start(writer);
  }
  if (error) {
    return *std::move(error);
  }
  log_thread = std::move(created);
  log_thread_running.store(log_thread.get(), std::memory_order_release);
  set_fatal_handler(&on_fatal);
  rt::add_start_hook(&attach_thread);
  attach_thread("main");
  return {};
}

void attach_thread(std::string_view name) {
  if (own_ring != nullptr) {
    return;
  }
  auto ring = std::make_unique<ThreadRing>(name);
  ThreadRing* const address = ring.get();
  Registry& registry = Registry::instance();
  {
    const std::lock_guard lock(registry.mutex);
    registry.rings.push_back(std::move(ring));
  }
  attachment.attach(address);
}

void set_level(Module module, Level level) noexcept {
  GSTACK_ASSERT(module < Module::count_);
  // relaxed: see enabled().
  detail::levels[static_cast<size_t>(module)].store(level, std::memory_order_relaxed);
}

void set_slot(SlotPoint slot) noexcept { own_slot = slot_index(slot); }

void shutdown() noexcept {
  const std::lock_guard lock(lifecycle);
  if (log_thread == nullptr) {
    return;
  }
  set_fatal_handler(nullptr);
  // A thread that fails now may use the log thread until the process ends. seq_cst: of the two
  // stores in on_fatal() and here one comes first, so either the load below sees the failure, or
  // on_fatal() finds no log thread.
  log_thread_running.store(nullptr, std::memory_order_seq_cst);
  if (fatal_entered.load(std::memory_order_seq_cst)) {
    wait_for_the_end();
    return;
  }
  log_thread->stop();
  log_thread.reset();
}

}  // namespace gstack::log
