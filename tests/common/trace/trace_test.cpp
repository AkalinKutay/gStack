// The files are read with the layout documented in dump_file.h, not with code of the module.

#include "common/trace/trace.h"

#include <gtest/gtest.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <csignal>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "common/rt/guard.h"
#include "tests/common/rt_guard/require.h"

GSTACK_REQUIRE_RT_GUARD();

namespace gstack::trace {
namespace {

namespace fs = std::filesystem;
constexpr int64_t kLong = 20'000'000'000;  // never reached

int64_t clock_ns(clockid_t clock) {
  timespec now{};
  clock_gettime(clock, &now);
  return int64_t{now.tv_sec} * 1'000'000'000 + now.tv_nsec;
}

struct FileEvent {
  int64_t time_ns;
  uint32_t slot, arg;
  uint16_t name, phase;
};
struct FileThread {
  uint32_t tid = 0;
  std::string name;
  std::vector<FileEvent> events;
};
struct TraceFile {
  int64_t trigger_ns = 0, unix_offset_ns = 0;
  uint32_t pid = 0;
  std::string reason;
  std::vector<std::string> names;
  std::vector<FileThread> threads;

  // Empty if no thread has this name.
  std::vector<FileEvent> events_of(const std::string& name) const {
    for (const FileThread& t : threads) {
      if (t.name == name) return t.events;
    }
    return {};
  }
};

class Bytes {
 public:
  explicit Bytes(const fs::path& path) : data_(fs::file_size(path), '\0') {
    std::ifstream file(path, std::ios::binary);
    file.read(data_.data(), static_cast<std::streamsize>(data_.size()));
    EXPECT_TRUE(file.good()) << path;
  }
  template <class T>
  T get() {
    T value{};
    EXPECT_LE(at_ + sizeof(T), data_.size());
    if (at_ + sizeof(T) <= data_.size()) std::memcpy(&value, data_.data() + at_, sizeof(T));
    at_ += sizeof(T);
    return value;
  }
  std::string text(size_t n) {
    std::string s = at_ + n <= data_.size() ? data_.substr(at_, n) : std::string();
    at_ += n;
    return s;
  }
  std::string text() { return text(get<uint16_t>()); }
  bool at_end() const { return at_ == data_.size(); }

 private:
  std::string data_;
  size_t at_ = 0;
};

TraceFile parse(const fs::path& path) {
  Bytes in(path);
  TraceFile f;
  EXPECT_EQ(in.text(8), "GSTRACE1");
  f.trigger_ns = in.get<int64_t>();
  f.unix_offset_ns = in.get<int64_t>();
  f.pid = in.get<uint32_t>();
  const auto names = in.get<uint32_t>();
  const auto threads = in.get<uint32_t>();
  f.reason = in.text();
  for (uint32_t i = 0; i < names; ++i) f.names.push_back(in.text());
  for (uint32_t i = 0; i < threads; ++i) {
    FileThread t;
    t.tid = in.get<uint32_t>();
    t.name = in.text();
    const auto count = in.get<uint64_t>();
    for (uint64_t k = 0; k < count && !in.at_end(); ++k) {
      FileEvent e{};
      e.time_ns = in.get<int64_t>();
      e.slot = in.get<uint32_t>();
      e.arg = in.get<uint32_t>();
      e.name = in.get<uint16_t>();
      e.phase = in.get<uint16_t>();
      t.events.push_back(e);
    }
    f.threads.push_back(std::move(t));
  }
  EXPECT_TRUE(in.at_end());
  return f;
}

rt::ThreadSpec named(std::string name) {
  rt::ThreadSpec spec;
  spec.name = std::move(name);
  return spec;
}

class TraceTest : public testing::Test {
 protected:
  void SetUp() override {
    std::string pattern = (fs::temp_directory_path() / "gstack-trace-XXXXXX").string();
    ASSERT_NE(mkdtemp(pattern.data()), nullptr);
    dir_ = pattern;
    config_.dir = pattern;
    config_.ring_mib = 1;
    config_.min_dump_interval_s = 0;
  }
  void TearDown() override {
    shutdown();
    fs::remove_all(dir_);
  }

  std::vector<fs::path> files() const {
    std::vector<fs::path> all;
    for (const auto& entry : fs::directory_iterator(dir_)) all.push_back(entry.path());
    std::sort(all.begin(), all.end());
    return all;
  }
  // Every file is complete as soon as it has its name.
  std::vector<fs::path> wait_for_files(size_t n) const {
    const int64_t end = clock_ns(CLOCK_MONOTONIC) + kLong;
    while (true) {
      std::vector<fs::path> all = files();
      std::erase_if(all, [](const fs::path& p) { return p.extension() != ".bin"; });
      if (all.size() >= n || clock_ns(CLOCK_MONOTONIC) > end) return all;
      usleep(1000);
    }
  }

  static void run_in_thread(const std::string& name, std::function<void()> body) {
    Result<rt::Thread> thread = rt::Thread::start(
        named(name),
        [](void* f, const std::atomic<bool>&) noexcept {
          (*static_cast<std::function<void()>*>(f))();
        },
        &body);
    ASSERT_TRUE(thread) << thread.error().message;
    thread.value().join();
  }

  fs::path dir_;
  Config config_;
};

TEST_F(TraceTest, FileHoldsTheEventsOfAThread) {
  const EventId encode = event("encode");
  const EventId late = event("late");
  EXPECT_EQ(event("encode").v, encode.v);
  ASSERT_NE(encode.v, late.v);
  ASSERT_TRUE(init(config_, named("trace")));

  int64_t before = 0;
  int64_t after = 0;
  uint32_t tid = 0;
  run_in_thread("l1-dl", [&] {
    tid = static_cast<uint32_t>(gettid());
    before = clock_ns(CLOCK_MONOTONIC);
    {
      const rt::RtScope guard;
      const Scope scope(encode, 41);
      emit(late, Phase::instant, UINT32_MAX, 0xfedcba98);
    }
    after = clock_ns(CLOCK_MONOTONIC);
    EXPECT_TRUE(dump_and_wait("a reason/x", kLong));
  });

  ASSERT_EQ(files().size(), 1U);
  const std::string name = files()[0].filename().string();
  EXPECT_TRUE(name.starts_with("trace-2")) << name;
  EXPECT_TRUE(name.ends_with("-" + std::to_string(getpid()) + "-a_reason_x.bin")) << name;

  const TraceFile file = parse(files()[0]);
  EXPECT_EQ(file.reason, "a reason/x");
  EXPECT_EQ(file.pid, static_cast<uint32_t>(getpid()));
  EXPECT_NEAR(static_cast<double>(file.unix_offset_ns),
              static_cast<double>(clock_ns(CLOCK_REALTIME) - clock_ns(CLOCK_MONOTONIC)), 1e8);
  ASSERT_EQ(file.threads.size(), 1U);  // the trace thread has no ring
  const FileThread& thread = file.threads[0];
  EXPECT_EQ(thread.name, "l1-dl");
  EXPECT_EQ(thread.tid, tid);
  ASSERT_EQ(thread.events.size(), 3U);
  const std::array<std::array<uint32_t, 4>, 3> expected = {{
      {encode.v, 0, 41, 0},
      {late.v, 2, UINT32_MAX, 0xfedcba98},
      {encode.v, 1, 41, 0},
  }};
  constexpr int64_t kClockError = 100'000;
  int64_t last = before - kClockError;
  for (size_t i = 0; i < expected.size(); ++i) {
    const FileEvent& e = thread.events[i];
    EXPECT_EQ((std::array<uint32_t, 4>{e.name, e.phase, e.slot, e.arg}), expected[i]) << i;
    EXPECT_GE(e.time_ns, last);
    last = e.time_ns;
  }
  EXPECT_LE(last, after + kClockError);
  EXPECT_GE(file.trigger_ns, last);
  EXPECT_EQ(file.names.at(encode.v), "encode");
  EXPECT_EQ(file.names.at(late.v), "late");
}

// 1 MiB holds 2^20 / 24 = 43 690 events; the oldest one may be in work and is left out.
TEST_F(TraceTest, RingKeepsTheNewestEvents) {
  constexpr uint32_t kHeld = 43'690 - 1;
  constexpr uint32_t kWritten = 100'000;
  const EventId id = event("n");
  config_.dump_ms = 1'000'000;
  ASSERT_TRUE(init(config_, named("trace")));
  run_in_thread("writer", [&] {
    for (uint32_t i = 0; i < kWritten; ++i) emit(id, Phase::instant, i, ~i);
    ASSERT_TRUE(dump_and_wait("full", kLong));
  });
  const TraceFile file = parse(files().at(0));
  const std::vector<FileEvent>& events = file.threads.at(0).events;
  ASSERT_EQ(events.size(), kHeld);
  for (uint32_t i = 0; i < kHeld; ++i) {
    ASSERT_EQ(events[i].slot, kWritten - kHeld + i);
    ASSERT_EQ(events[i].arg, ~events[i].slot);
  }
}

TEST_F(TraceTest, OnlyTheTimeBeforeTheTriggerIsWritten) {
  const EventId id = event("n");
  config_.dump_ms = 100;
  ASSERT_TRUE(init(config_, named("trace")));
  run_in_thread("writer", [&] {
    emit(id, Phase::instant, 1);
    usleep(150'000);
    emit(id, Phase::instant, 2);
    ASSERT_TRUE(dump_and_wait("window", kLong));
  });
  const TraceFile file = parse(files().at(0));
  const std::vector<FileEvent>& events = file.threads.at(0).events;
  ASSERT_EQ(events.size(), 1U);
  EXPECT_EQ(events[0].slot, 2U);
}

TEST_F(TraceTest, TriggerFromRealTimePathAndSignalHandler) {
  const EventId id = event("n");
  ASSERT_TRUE(init(config_, named("trace")));
  struct sigaction action {};
  struct sigaction old {};
  action.sa_handler = [](int) { trigger("signal"); };
  ASSERT_EQ(sigaction(SIGUSR1, &action, &old), 0);
  run_in_thread("ran-slot", [&] {
    {
      const rt::RtScope guard;
      emit(id, Phase::instant, 5);
      trigger("dl_slot_missed");
    }
    ASSERT_EQ(wait_for_files(1).size(), 1U);
    raise(SIGUSR1);
    ASSERT_EQ(wait_for_files(2).size(), 2U);
  });
  sigaction(SIGUSR1, &old, nullptr);
  const TraceFile first = parse(files().at(0));
  EXPECT_EQ(first.reason, "dl_slot_missed");
  const std::vector<FileEvent> events = first.events_of("ran-slot");
  ASSERT_FALSE(events.empty());
  EXPECT_EQ(events[0].slot, 5U);
  EXPECT_EQ(parse(files().at(1)).reason, "signal");
}

TEST_F(TraceTest, MinimumIntervalBetweenFiles) {
  config_.min_dump_interval_s = 3600;
  ASSERT_TRUE(init(config_, named("trace")));
  trigger("first");
  ASSERT_EQ(wait_for_files(1).size(), 1U);
  trigger("second");
  shutdown();  // handles what was triggered before
  ASSERT_EQ(files().size(), 1U);
  EXPECT_EQ(parse(files()[0]).reason, "first");

  // The handler of fatal errors must get its file.
  ASSERT_TRUE(init(config_, named("trace")));
  trigger("third");
  ASSERT_EQ(wait_for_files(2).size(), 2U);
  EXPECT_TRUE(dump_and_wait("fatal", kLong));
  EXPECT_EQ(files().size(), 3U);
}

// Writers never wait for the reader, and what the reader takes is whole and without a gap.
TEST_F(TraceTest, DumpWhileThreadsWrite) {
  constexpr size_t kWriters = 4;
  constexpr int kDumps = 8;
  static const EventId id = event("n");
  config_.dump_ms = 1'000'000;
  ASSERT_TRUE(init(config_, named("trace")));
  std::vector<rt::Thread> writers;
  std::atomic<uint32_t> running{0};
  for (size_t i = 0; i < kWriters; ++i) {
    auto thread = rt::Thread::start(
        named("writer/" + std::to_string(i)),
        [](void* count, const std::atomic<bool>& stop) noexcept {
          const rt::RtScope guard;
          for (uint32_t n = 0; !stop.load(std::memory_order_relaxed); ++n) {
            emit(id, static_cast<Phase>(n % 3), n, n * 2654435761U);
            if (n == 50'000) static_cast<std::atomic<uint32_t>*>(count)->fetch_add(1);
          }
        },
        &running);
    ASSERT_TRUE(thread);
    writers.push_back(std::move(thread).value());
  }
  while (running.load() < kWriters) usleep(1000);  // every ring is full
  for (int i = 0; i < kDumps; ++i) ASSERT_TRUE(dump_and_wait("busy", kLong));
  writers.clear();

  ASSERT_EQ(files().size(), size_t{kDumps});
  for (const fs::path& path : files()) {
    const TraceFile file = parse(path);
    ASSERT_EQ(file.threads.size(), kWriters);
    for (const FileThread& thread : file.threads) {
      for (size_t i = 0; i < thread.events.size(); ++i) {
        const FileEvent& e = thread.events[i];
        ASSERT_EQ(e.name, id.v);
        ASSERT_EQ(e.phase, e.slot % 3);
        ASSERT_EQ(e.arg, e.slot * 2654435761U);
        if (i > 0) {
          ASSERT_EQ(e.slot, thread.events[i - 1].slot + 1);
          ASSERT_GE(e.time_ns, thread.events[i - 1].time_ns);
        }
      }
    }
  }
}

// The trigger comes while the file of an earlier one is being written, and shutdown() right after
// it.
TEST_F(TraceTest, TriggerDuringADump) {
  const EventId id = event("n");
  config_.ring_mib = 16;  // 699 000 events take a while
  config_.dump_ms = 1'000'000;
  ASSERT_TRUE(init(config_, named("trace")));
  const auto dump_runs = [this] {
    const std::vector<fs::path> all = files();
    return std::any_of(all.begin(), all.end(),
                       [](const fs::path& p) { return p.extension() == ".partial"; });
  };
  int rounds = 0;
  bool during = false;
  run_in_thread("writer", [&] {
    for (uint32_t i = 0; i < 699'000; ++i) emit(id, Phase::instant, i);
    for (; !during && rounds < 20; ++rounds) {
      trigger("first");
      while (!dump_runs()) usleep(100);
      trigger("second");
      during = dump_runs();  // false: this thread was interrupted, so the round has shown nothing
      if (!during) dump_and_wait("next round", kLong);
    }
    shutdown();
  });
  EXPECT_TRUE(during);
  int served = 0;
  for (const fs::path& path : files()) served += path.string().ends_with("-second.bin") ? 1 : 0;
  EXPECT_EQ(served, rounds);
}

// None of the triggers may leave the request slot blocked.
TEST_F(TraceTest, ManyTriggers) {
  ASSERT_TRUE(init(config_, named("trace")));
  std::vector<std::thread> threads;
  threads.reserve(4);
  for (int i = 0; i < 4; ++i) {
    threads.emplace_back([] {
      for (int k = 0; k < 200; ++k) {
        trigger("many");
        usleep(50);
      }
    });
  }
  for (std::thread& t : threads) t.join();
  // The last trigger may still wait. It is served between these two.
  EXPECT_TRUE(dump_and_wait("last", kLong));
  EXPECT_TRUE(dump_and_wait("last", kLong));
  trigger("still works");
  shutdown();
  size_t last = 0;
  for (const fs::path& path : files()) {
    last += path.string().ends_with("still_works.bin") ? 1U : 0U;
  }
  EXPECT_EQ(last, 1U);
}

TEST_F(TraceTest, OffWithoutInit) {
  const EventId id = event("n");
  emit(id, Phase::instant, 1);
  trigger("nobody");
  EXPECT_FALSE(dump_and_wait("nobody", kLong));
  shutdown();
  run_in_thread("early", [&] { emit(id, Phase::instant, 1); });

  // Threads that rt::Thread did not start have no ring; an ended thread takes its ring along.
  ASSERT_TRUE(init(config_, named("trace")));
  emit(id, Phase::instant, 2);
  run_in_thread("ended", [&] { emit(id, Phase::instant, 3); });
  EXPECT_TRUE(dump_and_wait("empty", kLong));
  EXPECT_TRUE(parse(files().at(0)).threads.empty());
  shutdown();
  trigger("after shutdown");
  const int64_t before = clock_ns(CLOCK_MONOTONIC);
  EXPECT_FALSE(dump_and_wait("after shutdown", kLong));
  EXPECT_LT(clock_ns(CLOCK_MONOTONIC) - before, kLong / 2);  // it does not wait for nobody
  EXPECT_EQ(files().size(), 1U);
}

TEST_F(TraceTest, NoDirectoryNoTracing) {
  const EventId id = event("n");
  ASSERT_TRUE(init({}, named("trace")));
  run_in_thread("untraced", [&] { emit(id, Phase::instant, 1); });
  EXPECT_FALSE(dump_and_wait("nobody", kLong));
  ASSERT_TRUE(init(config_, named("trace")));  // it was not running
}

TEST_F(TraceTest, InvalidConfiguration) {
  Config bad = config_;
  bad.ring_mib = 0;
  EXPECT_EQ(init(bad, named("trace")).error().code, Errc::out_of_range);
  bad.ring_mib = 1025;
  EXPECT_EQ(init(bad, named("trace")).error().code, Errc::out_of_range);
  bad = config_;
  bad.dump_ms = 0;
  EXPECT_EQ(init(bad, named("trace")).error().code, Errc::out_of_range);
  bad = config_;
  bad.dir = (dir_ / "missing").string();
  EXPECT_EQ(init(bad, named("trace")).error().code, Errc::not_found);
  bad.dir = (dir_ / "file").string();
  std::ofstream(bad.dir) << "x";
  EXPECT_EQ(init(bad, named("trace")).error().code, Errc::invalid_argument);
  EXPECT_EQ(init(config_, named("a name of 16 chr")).error().code, Errc::invalid_argument);

  ASSERT_TRUE(init(config_, named("trace")));
  EXPECT_EQ(init(config_, named("trace")).error().code, Errc::invalid_state);
}

TEST_F(TraceTest, FailedWriteIsReportedAndLeavesNothing) {
  ASSERT_TRUE(init(config_, named("trace")));
  fs::remove_all(dir_);
  testing::internal::CaptureStderr();
  EXPECT_TRUE(dump_and_wait("lost", kLong));  // the attempt is over
  const std::string text = testing::internal::GetCapturedStderr();
  EXPECT_NE(text.find("error: trace: cannot write " + dir_.string()), std::string::npos) << text;
  EXPECT_NE(text.find("No such file or directory"), std::string::npos) << text;
}

}  // namespace
}  // namespace gstack::trace
