#include "common/trace/trace.h"

#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <ctime>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <system_error>
#include <utility>
#include <vector>

#include "common/buffer/notifier.h"
#include "common/buffer/region.h"
#include "common/trace/detail/request.h"
#include "common/trace/dump_file.h"
#include "common/types.h"

namespace gstack::trace {

__thread detail::Ring* detail::ring = nullptr;

namespace {

using detail::ClockPoint;
using detail::Event;
using detail::Ring;

using Request = detail::Request<gstack::detail::StdSync>;

constexpr int64_t kNsPerSecond = 1'000'000'000;

// The ring of one thread and the memory below it.
class ThreadRing {
 public:
  ThreadRing(std::string_view name, MappedRegion memory)
      : name_(name),
        tid_(static_cast<uint32_t>(gettid())),
        memory_(std::move(memory)),
        ring_(words(memory_.bytes())) {}

  const std::string& name() const noexcept { return name_; }
  uint32_t tid() const noexcept { return tid_; }
  Ring& ring() noexcept { return ring_; }

 private:
  static std::span<Ring::Word> words(std::span<std::byte> bytes) noexcept {
    const size_t events = bytes.size() / (sizeof(Ring::Word) * Ring::kWordsPerEvent);
    auto* const first = reinterpret_cast<Ring::Word*>(bytes.data());
    std::uninitialized_value_construct_n(first, events * Ring::kWordsPerEvent);
    return {first, events * Ring::kWordsPerEvent};
  }

  std::string name_;
  uint32_t tid_;
  MappedRegion memory_;
  Ring ring_;
};

// Exists from the first init() to the end of the process: a real-time thread may be inside
// trigger() while shutdown() runs.
struct Tracer {
  std::mutex mutex;  // rings, names
  std::vector<std::shared_ptr<ThreadRing>> rings;
  std::vector<std::string> names;

  std::atomic<bool> enabled{false};
  std::atomic<uint32_t> ring_mib{0};

  Request triggered, urgent;
  Notifier wake{0};
  Notifier urgent_done{0};

  // Trace thread only, set before it starts.
  Config config;
  std::vector<Event> events;

  static Tracer& instance() {
    static Tracer& tracer = *new Tracer;
    return tracer;
  }

  void run(const std::atomic<bool>& stop);
  void dump(const char* reason, uint64_t trigger_ticks);
};

// For the real-time path, which must not run the initialization of a static object.
constinit std::atomic<Tracer*> tracer_ready{nullptr};

std::mutex lifecycle;
std::optional<rt::Thread> writer_thread;
thread_local bool is_writer = false;

// A main() that returns without shutdown(), for example after a failed start, must not wait for the
// thread forever.
struct AtExit {
  AtExit() = default;
  AtExit(const AtExit&) = delete;
  AtExit& operator=(const AtExit&) = delete;
  ~AtExit() { shutdown(); }
};
const AtExit at_exit;  // destroyed before what is above

// Takes the ring out of the list when the thread ends; a dump that runs keeps its own reference.
class Attachment {
 public:
  Attachment() = default;
  Attachment(const Attachment&) = delete;
  Attachment& operator=(const Attachment&) = delete;
  ~Attachment() {
    if (ring_ != nullptr) {
      detail::ring = nullptr;
      Tracer& tracer = Tracer::instance();
      const std::lock_guard lock(tracer.mutex);
      std::erase(tracer.rings, ring_);
    }
  }
  void attach(std::shared_ptr<ThreadRing> ring) {
    ring_ = std::move(ring);
    detail::ring = &ring_->ring();
  }

 private:
  std::shared_ptr<ThreadRing> ring_;
};
thread_local Attachment attachment;

void attach_thread(std::string_view name) {
  Tracer& tracer = Tracer::instance();
  if (!tracer.enabled.load(std::memory_order_acquire)) {
    return;
  }
  const size_t bytes = size_t{tracer.ring_mib.load(std::memory_order_relaxed)} << 20;
  Result<MappedRegion> memory = MappedRegion::create(bytes, PageSize::k4K);
  if (!memory) {
    std::fprintf(stderr, "error: trace: no ring for thread '%.*s': %s\n",
                 static_cast<int>(name.size()), name.data(), memory.error().message.c_str());
    return;
  }
  auto ring = std::make_shared<ThreadRing>(name, std::move(memory).value());
  {
    const std::lock_guard lock(tracer.mutex);
    tracer.rings.push_back(ring);
  }
  attachment.attach(std::move(ring));
}

std::string describe(int error) { return std::generic_category().message(error); }

// trace-20261223T114022.123-4711-dl_slot_missed.bin; UTC, so that names sort by time.
std::string file_name(const ClockPoint& clock, std::string_view reason) {
  const time_t seconds = clock.unix_ns / kNsPerSecond;
  tm utc{};
  gmtime_r(&seconds, &utc);
  std::array<char, 80> text{};
  const size_t length = std::strftime(text.data(), text.size(), "trace-%Y%m%dT%H%M%S", &utc);
  std::snprintf(text.data() + length, text.size() - length, ".%03d-%d-",
                static_cast<int>(clock.unix_ns / 1'000'000 % 1000), getpid());
  std::string name = text.data();
  for (const char c : reason) {
    const bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
    name += plain || c == '_' || c == '-' ? c : '_';
  }
  return name + ".bin";
}

void Tracer::run(const std::atomic<bool>& stop) {
  is_writer = true;
  const int64_t interval = int64_t{config.min_dump_interval_s} * kNsPerSecond;
  std::optional<int64_t> last_ns;
  while (true) {
    const uint32_t seen = wake.prepare();
    // Before the requests: what was triggered before shutdown() is served.
    const bool last = stop.load(std::memory_order_acquire);
    if (const char* const reason = urgent.reason()) {
      dump(reason, urgent.ticks());
      urgent.clear();  // now, so that threads that fail together share the file
      urgent_done.notify();
    }
    if (const char* const reason = triggered.reason()) {
      const uint64_t trigger_ticks = triggered.ticks();
      triggered.clear();  // first, so that a trigger during the dump is not lost
      const int64_t now_ns = ClockPoint::now().mono_ns;
      if (!last_ns || now_ns - *last_ns >= interval) {
        dump(reason, trigger_ticks);
        last_ns = now_ns;
      }
    }
    if (last) {
      return;
    }
    wake.wait(seen);
  }
}

void Tracer::dump(const char* reason, uint64_t trigger_ticks) {
  std::vector<std::shared_ptr<ThreadRing>> threads;
  std::vector<std::string> event_names;
  {
    const std::lock_guard lock(mutex);
    threads = rings;
    event_names = names;
  }
  const ClockPoint clock = ClockPoint::now();
  constexpr uint64_t kSample = uint64_t{1} << 32;  // long enough for an exact rate
  const uint64_t ticks_per_ms =
      kSample * 1'000'000 / static_cast<uint64_t>(arch::ticks_to_ns(kSample));
  const uint64_t window = config.dump_ms * ticks_per_ms;
  const uint64_t oldest = trigger_ticks > window ? trigger_ticks - window : 0;

  const std::string path = config.dir + "/" + file_name(clock, reason);
  detail::DumpFile file(path);
  file.header(clock, trigger_ticks, reason, event_names, static_cast<uint32_t>(threads.size()));
  for (const std::shared_ptr<ThreadRing>& thread : threads) {
    events.resize(thread->ring().capacity());
    const size_t n = thread->ring().copy_newest(events, oldest);
    file.thread(thread->tid(), thread->name(), std::span(events).first(n), clock);
  }
  if (const int error = file.finish(); error != 0) {
    std::fprintf(stderr, "error: trace: cannot write %s: %s\n", path.c_str(),
                 describe(error).c_str());
  }
}

std::optional<Error> check(const Config& config) {
  if (config.ring_mib == 0 || config.ring_mib > kMaxRingMib) {
    return Error{Errc::out_of_range,
                 "trace: ring_mib must be from 1 to " + std::to_string(kMaxRingMib)};
  }
  if (config.dump_ms == 0) {
    return Error{Errc::out_of_range, "trace: dump_ms must not be 0"};
  }
  struct stat status {};
  if (stat(config.dir.c_str(), &status) != 0) {
    return Error{Errc::not_found, "trace: directory " + config.dir + ": " + describe(errno)};
  }
  if (!S_ISDIR(status.st_mode)) {
    return Error{Errc::invalid_argument, "trace: " + config.dir + " is not a directory"};
  }
  if (access(config.dir.c_str(), W_OK | X_OK) != 0) {
    return Error{Errc::permission_denied,
                 "trace: directory " + config.dir + ": " + describe(errno)};
  }
  return std::nullopt;
}

}  // namespace

Result<void> init(const Config& config, const rt::ThreadSpec& writer) {
  const std::lock_guard lock(lifecycle);
  if (writer_thread) {
    return Error{Errc::invalid_state, "trace: already started"};
  }
  if (config.dir.empty()) {
    return {};
  }
  if (std::optional<Error> error = check(config)) {
    return *std::move(error);
  }
  Tracer& tracer = Tracer::instance();
  tracer.config = config;
  tracer.triggered.clear();
  tracer.urgent.clear();
  Result<rt::Thread> thread = rt::Thread::start(
      writer,
      [](void* self, const std::atomic<bool>& stop) noexcept {
        static_cast<Tracer*>(self)->run(stop);
      },
      &tracer);
  if (!thread) {
    return thread.error();
  }
  writer_thread.emplace(std::move(thread).value());

  tracer.ring_mib.store(config.ring_mib, std::memory_order_relaxed);
  tracer.enabled.store(true, std::memory_order_release);
  rt::add_start_hook(&attach_thread);
  tracer_ready.store(&tracer, std::memory_order_release);
  return {};
}

void shutdown() noexcept {
  const std::lock_guard lock(lifecycle);
  if (!writer_thread) {
    return;
  }
  Tracer& tracer = Tracer::instance();
  tracer_ready.store(nullptr, std::memory_order_relaxed);
  tracer.enabled.store(false, std::memory_order_relaxed);
  writer_thread->request_stop();
  tracer.wake.notify();
  writer_thread.reset();
}

EventId event(std::string_view name) {
  Tracer& tracer = Tracer::instance();
  const std::lock_guard lock(tracer.mutex);
  const auto found = std::find(tracer.names.begin(), tracer.names.end(), name);
  const auto id = static_cast<size_t>(found - tracer.names.begin());
  GSTACK_ASSERT(id <= USHRT_MAX);
  if (found == tracer.names.end()) {
    tracer.names.emplace_back(name);
  }
  return {static_cast<uint16_t>(id)};
}

void trigger(const char* reason) noexcept {
  Tracer* const tracer = tracer_ready.load(std::memory_order_acquire);
  if (tracer != nullptr && tracer->triggered.post(reason, arch::ticks())) {
    tracer->wake.notify();
  }
}

bool dump_and_wait(const char* reason, int64_t timeout_ns) noexcept {
  Tracer* const tracer = tracer_ready.load(std::memory_order_acquire);
  if (tracer == nullptr || is_writer) {
    return false;
  }
  const uint32_t seen = tracer->urgent_done.prepare();
  if (tracer->urgent.post(reason, arch::ticks())) {
    tracer->wake.notify();
  }
  return tracer->urgent_done.wait_until(seen, ClockPoint::now().mono_ns + timeout_ns);
}

}  // namespace gstack::trace
