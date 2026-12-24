#include "common/log/log.h"

#include <fcntl.h>
#include <gtest/gtest.h>
#include <poll.h>
#include <pthread.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <limits>
#include <regex>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "common/arch/arch.h"
#include "common/crypto/secret.h"
#include "common/log/console.h"
#include "common/metrics/metrics.h"
#include "common/rt/guard.h"
#include "common/trace/trace.h"
#include "tests/common/log/support.h"
#include "tests/common/rt_guard/require.h"

GSTACK_REQUIRE_RT_GUARD();

namespace gstack::log {
namespace {

namespace fs = std::filesystem;
using Lines = std::vector<std::string>;

constexpr size_t kRing = 1024;  // records of a thread's ring

static_assert(!detail::Argument<crypto::Key128> && !detail::Argument<crypto::Key256> &&
              !detail::Argument<crypto::SecretBytes<48>>);

void run_in_thread(const rt::ThreadSpec& spec, std::function<void()> body) {
  Result<rt::Thread> thread = rt::Thread::start(
      spec,
      [](void* f, const std::atomic<bool>&) noexcept {
        (*static_cast<std::function<void()>*>(f))();
      },
      &body);
  ASSERT_TRUE(thread) << thread.error().message;
  thread.value().join();
}

TEST_F(LogTest, LineFormat) {
  timespec before{};
  clock_gettime(CLOCK_REALTIME, &before);
  ASSERT_TRUE(init(config_, named("log")));
  GSTACK_LOG(phy, warn, "late slot={} margin_us={}", 7, -12);
  run_in_thread(named("ran-slot"), [] {  // the slot belongs to the thread
    set_slot({3, 512, 7});
    GSTACK_LOG(core, info, "no arguments");
  });
  shutdown();
  timespec after{};
  clock_gettime(CLOCK_REALTIME, &after);

  const Lines lines = read_lines(config_.path);
  ASSERT_EQ(lines.size(), 2U);
  EXPECT_TRUE(std::regex_match(
      lines[0], std::regex(R"(\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d\.\d{6} \[slot -\] \[PHY\] \[W\] )"
                           R"(late slot=7 margin_us=-12)")))
      << lines[0];
  EXPECT_EQ(without_time(lines[1]), "[slot 512.7] [CORE] [I] no arguments");
  for (const std::string& line : lines) {
    tm local{};
    ASSERT_NE(strptime(line.c_str(), "%Y-%m-%dT%H:%M:%S", &local), nullptr);
    local.tm_isdst = -1;
    const double seconds = static_cast<double>(mktime(&local)) + std::stod(line.substr(19, 7));
    EXPECT_GE(seconds, static_cast<double>(before.tv_sec) + 1e-9 * double(before.tv_nsec) - 1e-3);
    EXPECT_LE(seconds, static_cast<double>(after.tv_sec) + 1e-9 * double(after.tv_nsec) + 1e-3);
  }
}

enum class Small : uint8_t { value = 200 };
enum class Negative : int64_t { value = std::numeric_limits<int64_t>::min() };
enum Plain { plain_value = 3 };

TEST_F(LogTest, EveryArgumentType) {
  ASSERT_TRUE(init(config_, named("log")));
  const std::string gone = "text";
  GSTACK_LOG(mac, info, "{} {} {} {} {}", true, 'c', int8_t{-5}, uint8_t{250}, int16_t{-300});
  GSTACK_LOG(mac, info, "{} {} {}", UINT32_MAX, INT64_MIN, UINT64_MAX);
  GSTACK_LOG(mac, info, "{} {:.3f} {}", 0.5F, 2.0 / 3.0, 1.25L);
  GSTACK_LOG(mac, info, "{} {} {}", Small::value, Negative::value, plain_value);
  GSTACK_LOG(mac, info, "[{:>6}] [{}] {:#x}", std::string_view(gone), std::string_view(), 255);
  GSTACK_LOG(mac, info, "{1} {0}", 1, std::string_view("swapped"));
  EXPECT_EQ(
      finish(),
      (Lines{"[slot -] [MAC] [I] true c -5 250 -300",
             "[slot -] [MAC] [I] 4294967295 -9223372036854775808 18446744073709551615",
             "[slot -] [MAC] [I] 0.5 0.667 1.25", "[slot -] [MAC] [I] 200 -9223372036854775808 3",
             "[slot -] [MAC] [I] [  text] [] 0xff", "[slot -] [MAC] [I] swapped 1"}));
}

// 108 bytes: a length byte for each text, 8 for the number.
TEST_F(LogTest, LongTextIsCutVisibly) {
  ASSERT_TRUE(init(config_, named("log")));
  const std::string full(107, 'a');
  const std::string longer(108, 'b');
  GSTACK_LOG(rrc, info, "{}", std::string_view(full));
  GSTACK_LOG(rrc, info, "{}", std::string_view(longer));
  GSTACK_LOG(rrc, info, "{} {} {}", std::string_view(longer), uint64_t{42}, std::string_view("x"));
  GSTACK_LOG(rrc, info, "{} {}", std::string_view(full).substr(5), std::string_view("wxyz"));
  const std::string prefix = "[slot -] [RRC] [I] ";
  EXPECT_EQ(finish(), (Lines{prefix + full, prefix + std::string(104, 'b') + "...",
                             prefix + std::string(95, 'b') + "... 42 ",
                             prefix + std::string(102, 'a') + " wxyz"}));
}

// A text that comes from the network must not forge a line or drive the terminal.
TEST_F(LogTest, OneMessageIsOneLine) {
  ASSERT_TRUE(init(config_, named("log")));
  GSTACK_LOG(ngap, warn, "name={}", std::string_view("x\n2026 [PHY] forged\r\x1b[2J\x7f\0y", 27));
  GSTACK_LOG(ngap, warn, "utf8={}", std::string_view("Türkiye"));
  EXPECT_EQ(finish(), (Lines{"[slot -] [NGAP] [W] name=x\\x0a2026 [PHY] "
                             "forged\\x0d\\x1b[2J\\x7f\\x00y",
                             "[slot -] [NGAP] [W] utf8=Türkiye"}));
}

TEST_F(LogTest, LevelsPerModule) {
  config_.levels.fill(Level::warn);
  config_.levels[static_cast<size_t>(Module::rlc)] = Level::trace;
  ASSERT_TRUE(init(config_, named("log")));
  int evaluated = 0;
  GSTACK_LOG(phy, info, "hidden {}", ++evaluated);
  GSTACK_LOG(phy, warn, "shown");
  GSTACK_LOG(ngap, debug, "hidden {}", ++evaluated);
  set_level(Module::ngap, Level::debug);
  GSTACK_LOG(ngap, debug, "now shown {}", ++evaluated);
  GSTACK_LOG(ngap, trace, "hidden {}", ++evaluated);
  set_level(Module::phy, Level::fatal);
  GSTACK_LOG(phy, error, "hidden {}", ++evaluated);
  GSTACK_LOG(rlc, error, "rlc");
  Lines expected = {"[slot -] [PHY] [W] shown", "[slot -] [NGAP] [D] now shown 1",
                    "[slot -] [RLC] [E] rlc"};
#if GSTACK_LOG_RT_DEBUG
  GSTACK_LOG(rlc, trace, "detail");
  expected.emplace_back("[slot -] [RLC] [T] detail");
#endif
  EXPECT_EQ(finish(), expected);
  EXPECT_EQ(evaluated, 1);
}

// The hook of rt::Thread attaches the ring. A thread that ends takes nothing with it.
TEST_F(LogTest, EveryRtThreadHasARing) {
  ASSERT_TRUE(init(config_, named("log")));
  const uint64_t unattached = metrics::counter("log_dropped", "unattached").value();
  for (int i = 0; i < 40; ++i) {
    run_in_thread(named("short-" + std::to_string(i)), [i] {
      const rt::RtScope guard;
      set_slot(slot_point(i));
      GSTACK_LOG(gnb, info, "thread={}", i);
    });
  }
  GSTACK_LOG(gnb, info, "main");  // its slot is its own
  EXPECT_EQ(metrics::counter("log_dropped", "unattached").value(), unattached);

  std::thread([] { GSTACK_LOG(gnb, info, "nobody reads this"); }).join();
  EXPECT_EQ(metrics::counter("log_dropped", "unattached").value(), unattached + 1);
  std::thread([] {
    attach_thread("foreign");
    attach_thread("again");
    GSTACK_LOG(gnb, info, "foreign");
  }).join();

  Lines expected;
  for (int i = 0; i < 40; ++i) {
    expected.push_back("[slot " + std::to_string(i / 20) + "." + std::to_string(i % 20) +
                       "] [GNB] [I] thread=" + std::to_string(i));
  }
  expected.emplace_back("[slot -] [GNB] [I] main");
  expected.emplace_back("[slot -] [GNB] [I] foreign");
  EXPECT_EQ(finish(), expected);
}

// Nothing is lost while the rings have room, each thread's messages keep their order, and the file
// is sorted by time.
TEST_F(LogTest, ManyThreads) {
  constexpr int kThreads = 6;
  constexpr int kBursts = 30;
  constexpr int kBurst = 200;
  ASSERT_TRUE(init(config_, named("log")));
  std::atomic<uint64_t> read_count{0};
  std::atomic<bool> done{false};
  std::vector<std::thread> threads;
  threads.reserve(kThreads);
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([t, &read_count] {
      attach_thread("many-" + std::to_string(t));
      for (int b = 0; b < kBursts; ++b) {
        for (int i = 0; i < kBurst; ++i) {
          GSTACK_LOG(pdcp, info, "t={} n={} text={}", t, b * kBurst + i, std::string_view("abc"));
        }
        // Waits for the log thread instead of a fixed time: the machine may be busy.
        const uint64_t lines = static_cast<uint64_t>(b + 1) * kBurst;
        while (read_count.load() + kRing / 2 < lines) usleep(1000);
      }
    });
  }
  std::thread reader([&] {
    // The slowest thread counts.
    while (!done.load()) {
      std::array<uint64_t, kThreads> seen{};
      for (const std::string& line : read_lines(config_.path)) {
        const size_t at = line.find(" t=");
        if (at != std::string::npos && line.find("text=abc") != std::string::npos) {
          ++seen[static_cast<size_t>(line[at + 3] - '0')];
        }
      }
      read_count.store(*std::min_element(seen.begin(), seen.end()));
      usleep(5000);
    }
  });
  for (std::thread& t : threads) t.join();
  done.store(true);
  reader.join();
  shutdown();

  std::array<int, kThreads> next{};
  std::string last_time;
  size_t unordered = 0;
  const Lines lines = read_lines(config_.path);
  for (const std::string& line : lines) {
    int t = 0;
    int n = 0;
    ASSERT_EQ(std::sscanf(without_time(line).c_str(), "[slot -] [PDCP] [I] t=%d n=%d", &t, &n), 2)
        << line;
    ASSERT_EQ(n, next[static_cast<size_t>(t)]++);
    const std::string time = line.substr(0, 26);
    unordered += time < last_time ? 1U : 0U;
    last_time = time;
  }
  EXPECT_EQ(lines.size(), size_t{kThreads} * kBursts * kBurst);
  // Only a thread that is interrupted inside GSTACK_LOG may come late.
  EXPECT_LE(unordered, lines.size() / 100);
}

// Without a log thread nobody empties the ring, so the count is exact.
TEST_F(LogTest, FullRingDropsAndCounts) {
  constexpr uint64_t kLost = 77;
  metrics::Counter& dropped = metrics::counter("log_dropped", "full");
  EXPECT_EQ(dropped.value(), 0U);
  std::thread([&] {
    attach_thread("full");
    set_level(Module::phy, Level::info);
    const rt::RtScope guard;
    for (uint64_t i = 0; i < kRing + kLost; ++i) GSTACK_LOG(phy, info, "n={}", i);
    EXPECT_EQ(dropped.value(), kLost);
  }).join();
  ASSERT_TRUE(init(config_, named("log")));
  usleep(50'000);  // the log thread looks at the rings several times but notes the loss once
  const Lines lines = finish();
  ASSERT_EQ(lines.size(), kRing + 1);
  EXPECT_EQ(lines[0], "[slot -] [PHY] [I] n=0");
  EXPECT_EQ(lines[kRing - 1], "[slot -] [PHY] [I] n=1023");
  EXPECT_EQ(lines[kRing], "[slot -] [COMMON] [W] log messages dropped thread=full count=77");
  EXPECT_EQ(dropped.value(), kLost);
}

TEST_F(LogTest, FileIsRotated) {
  config_.rotate_bytes = 1000;
  config_.keep_files = 2;
  std::ofstream(config_.path) << std::string(400, 'o') << '\n';  // of an earlier run
  std::ofstream(config_.path + ".3") << "not ours\n";
  ASSERT_TRUE(init(config_, named("log")));
  // 27 + 20 + 52 + 1 = 100 bytes per line
  for (int i = 0; i < 50; ++i) GSTACK_LOG(core, info, "{:052}", i);
  shutdown();
  EXPECT_EQ(read_lines(config_.path + ".3"), Lines{"not ours"});
  EXPECT_FALSE(fs::exists(config_.path + ".4"));
  // Lines 0-4 beside the old one, then ten per file.
  int next = 25;
  for (const char* suffix : {".2", ".1", ""}) {
    const Lines lines = read_lines(config_.path + suffix);
    EXPECT_EQ(fs::file_size(config_.path + suffix), lines.size() * 100);
    EXPECT_EQ(lines.size(), std::string_view(suffix).empty() ? 5U : 10U) << suffix;
    for (const std::string& line : lines) {
      EXPECT_EQ(line.size(), 99U);
      EXPECT_EQ(std::stoi(line.substr(line.size() - 5)), next++);
    }
  }
  EXPECT_EQ(next, 50);
}

TEST_F(LogTest, RotationWithoutKeptFiles) {
  config_.rotate_bytes = 250;
  config_.keep_files = 0;
  ASSERT_TRUE(init(config_, named("log")));
  for (int i = 0; i < 5; ++i) GSTACK_LOG(core, info, "{:052}", i);
  GSTACK_LOG(core, info, "{:0300}", 5);  // longer than the limit, still whole
  shutdown();
  const Lines lines = read_lines(config_.path);
  ASSERT_EQ(lines.size(), 1U);
  EXPECT_TRUE(lines[0].ends_with("0005"));
  EXPECT_EQ(std::distance(fs::directory_iterator(dir_), fs::directory_iterator()), 1);
}

TEST_F(LogTest, ConsoleAndFileGetTheSame) {
  config_.console = true;
  testing::internal::CaptureStderr();
  ASSERT_TRUE(init(config_, named("log")));
  GSTACK_LOG(radio, error, "overflow count={}", 3);
  shutdown();
  const std::string console = testing::internal::GetCapturedStderr();
  const Lines lines = read_lines(config_.path);
  ASSERT_EQ(lines.size(), 1U);
  EXPECT_EQ(console, lines[0] + "\n");
  EXPECT_EQ(without_time(lines[0]), "[slot -] [RADIO] [E] overflow count=3");

  config_.path.clear();
  testing::internal::CaptureStderr();
  ASSERT_TRUE(init(config_, named("log")));
  GSTACK_LOG(radio, error, "console only");
  shutdown();
  EXPECT_TRUE(testing::internal::GetCapturedStderr().ends_with("[E] console only\n"));

  config_.console = false;
  testing::internal::CaptureStderr();
  ASSERT_TRUE(init(config_, named("log")));  // neither: the handler of fatal errors still works
  GSTACK_LOG(radio, error, "nowhere");
  shutdown();
  EXPECT_EQ(testing::internal::GetCapturedStderr(), "");
}

enum class Reader : uint8_t { terminal, pipe, socket };

// While the object lives, stderr leads to a reader that reads only when the test says so.
class RedirectedStderr {
 public:
  // A pipe holds 4096 bytes.
  explicit RedirectedStderr(Reader kind = Reader::pipe) : stderr_(dup(STDERR_FILENO)) {
    std::array<int, 2> ends{-1, -1};
    if (kind == Reader::terminal) {
      std::array<char, 64> name{};
      ends[0] = posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC);
      EXPECT_EQ(grantpt(ends[0]), 0);
      EXPECT_EQ(unlockpt(ends[0]), 0);
      EXPECT_EQ(ptsname_r(ends[0], name.data(), name.size()), 0);
      ends[1] = open(name.data(), O_RDWR | O_NOCTTY | O_CLOEXEC);
    } else if (kind == Reader::pipe) {
      EXPECT_EQ(pipe2(ends.data(), O_CLOEXEC), 0);
      EXPECT_EQ(fcntl(ends[1], F_SETPIPE_SZ, 4096), 4096);
    } else {
      EXPECT_EQ(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, ends.data()), 0);
    }
    EXPECT_EQ(dup2(ends[1], STDERR_FILENO), STDERR_FILENO);
    close(ends[1]);
    reader_ = ends[0];
  }
  RedirectedStderr(const RedirectedStderr&) = delete;
  RedirectedStderr& operator=(const RedirectedStderr&) = delete;
  ~RedirectedStderr() {
    dup2(stderr_, STDERR_FILENO);
    close(stderr_);
    close_reader();
  }
  void close_reader() {
    if (reader_ >= 0) close(std::exchange(reader_, -1));
  }
  // What is there now; waits for the first byte. Empty: nothing came in time.
  std::string read_some(int wait_ms = 10'000) const {
    pollfd stream{.fd = reader_, .events = POLLIN, .revents = 0};
    if (poll(&stream, 1, wait_ms) != 1) return {};
    std::array<char, 4096> text{};
    const ssize_t n = read(reader_, text.data(), text.size());
    return {text.data(), static_cast<size_t>(std::max<ssize_t>(n, 0))};
  }

 private:
  int stderr_;
  int reader_ = -1;
};

std::string reader_name(const testing::TestParamInfo<Reader>& info) {
  constexpr std::array<const char*, 3> kNames = {"Terminal", "Pipe", "Socket"};
  return kNames.at(static_cast<size_t>(info.param));
}
const auto kReaders = testing::Values(Reader::terminal, Reader::pipe, Reader::socket);

// 580 KB, more than the console and any of the readers hold.
constexpr int kMany = 4000;

void log_numbered(int n) {
  static const std::string padding(90, '.');
  GSTACK_LOG(core, info, "n={} {}", n, std::string_view(padding));
}

// Waits for the log thread instead of a fixed time: the machine may be busy. false: it stopped.
bool log_many(const std::string& path) {
  for (int n = 0; n < kMany; ++n) {
    log_numbered(n);
    if (n % 500 == 499) {
      int tries = 0;
      while (read_lines(path).size() <= static_cast<size_t>(n)) {
        if (++tries > 2000) return false;
        usleep(5000);
      }
    }
  }
  return true;
}

std::ptrdiff_t open_descriptors() {
  return std::distance(fs::directory_iterator("/proc/self/fd"), fs::directory_iterator());
}

class UnreadConsoleTest : public LogTest, public testing::WithParamInterface<Reader> {
 protected:
  void SetUp() override {
    LogTest::SetUp();
    config_.console = true;
  }
};
INSTANTIATE_TEST_SUITE_P(Readers, UnreadConsoleTest, kReaders, reader_name);

// As with a terminal after Ctrl-S: the file goes on, and the end does not wait.
TEST_P(UnreadConsoleTest, StopsNeitherTheFileNorShutdown) {
  RedirectedStderr console(GetParam());
  const std::ptrdiff_t descriptors = open_descriptors();
  ASSERT_TRUE(init(config_, named("log")));
  EXPECT_TRUE(log_many(config_.path));
  // Whoever shares stderr must not notice.
  EXPECT_EQ(fcntl(STDERR_FILENO, F_GETFL) & O_NONBLOCK, 0);
  std::atomic<bool> ended{false};
  std::thread ending([&ended] {
    shutdown();
    ended.store(true);
  });
  for (int i = 0; i < 1000 && !ended.load(); ++i) usleep(10'000);
  EXPECT_TRUE(ended.load()) << "shutdown() waits for the reader";
  EXPECT_EQ(open_descriptors(), descriptors);
  console.close_reader();  // ends such a wait
  ending.join();
  EXPECT_EQ(read_lines(config_.path).size(), size_t{kMany});
}

// The reader comes back: every line has arrived or was counted.
TEST_P(UnreadConsoleTest, LinesLeftOutAreCounted) {
  const RedirectedStderr console(GetParam());
  ASSERT_TRUE(init(config_, named("log")));
  ASSERT_TRUE(log_many(config_.path));
  int logged = kMany;
  int arrived = 0;
  int left_out = 0;
  std::string text;
  for (int quiet = 0; quiet < 200 && (left_out == 0 || arrived + left_out != logged);) {
    const std::string more = console.read_some(50);
    text += more;
    if (!more.empty()) continue;
    ++quiet;
    arrived = 0;
    left_out = 0;
    std::istringstream lines(text);
    for (std::string line; std::getline(lines, line);) {
      constexpr std::string_view kNote = "lines left out: ";
      const size_t note = line.find(kNote);
      if (note != std::string::npos) {
        left_out += std::stoi(line.substr(note + kNote.size()));
      } else {
        arrived += line.find(" n=") != std::string::npos ? 1 : 0;
      }
    }
    if (left_out == 0) log_numbered(logged++);  // the count comes with the next line
  }
  EXPECT_GT(left_out, 0);
  EXPECT_EQ(arrived + left_out, logged);
  EXPECT_NE(text.find(" n=0 "), std::string::npos);
}

TEST_P(UnreadConsoleTest, ReaderIsGone) {
  RedirectedStderr console(GetParam());
  console.close_reader();  // a write would end the process with SIGPIPE
  ASSERT_TRUE(init(config_, named("log")));
  GSTACK_LOG(core, info, "to the file");
  EXPECT_EQ(finish(), Lines{"[slot -] [CORE] [I] to the file"});
}

// Slow is not stopped: the last lines arrive.
TEST_P(UnreadConsoleTest, SlowReaderGetsEverything) {
  const RedirectedStderr stderr_reader(GetParam());
  detail::Console console;
  std::string sent;
  for (int i = 0; i < 2000; ++i) {
    const std::string line = std::to_string(i) + std::string(95, '.') + "\n";
    console.append(line);
    sent += line;
  }
  std::string received;
  std::thread reader([&] {
    while (received.size() < sent.size()) {
      std::string some = stderr_reader.read_some();
      if (some.empty()) break;
      std::erase(some, '\r');  // the terminal adds it
      received += some;
      usleep(500);
    }
  });
  console.flush(10'000);
  reader.join();
  EXPECT_TRUE(received == sent) << received.size() << " of " << sent.size() << " bytes";
}

TEST(Console, KeepsLinesForASlowReader) {
  const RedirectedStderr pipe;
  detail::Console console;
  std::string sent;
  for (int i = 0; i < 50; ++i) {
    const std::string line = std::string(99, static_cast<char>('A' + i)) + "\n";
    console.append(line);
    sent += line;
  }
  console.flush();
  EXPECT_EQ(pipe.read_some(), sent.substr(0, 4096));
  console.flush();
  EXPECT_EQ(pipe.read_some(), sent.substr(4096));
}

TEST(Console, CountsWhatDoesNotFit) {
  constexpr size_t kLimit = size_t{256} << 10;
  const RedirectedStderr pipe;
  detail::Console console;
  const std::string line = std::string(1023, 'x') + "\n";
  for (int i = 0; i < 300; ++i) console.append(line);  // 256 fit
  std::string received;
  while (received.size() < kLimit) {
    console.flush();
    received += pipe.read_some();
  }
  EXPECT_EQ(received.size(), kLimit);
  console.append("later\n");
  console.flush();
  EXPECT_EQ(pipe.read_some(), "log: the console was not read, lines left out: 44\nlater\n");
}

// The shell gives stdout and stderr the same open file, and with it one position.
TEST(Console, FileIsContinued) {
  testing::internal::CaptureStderr();
  EXPECT_EQ(write(STDERR_FILENO, "before\n", 7), 7);
  EXPECT_EQ(detail::write_stderr("text\n"), 5U);
  EXPECT_EQ(write(STDERR_FILENO, "after\n", 6), 6);
  EXPECT_EQ(testing::internal::GetCapturedStderr(), "before\ntext\nafter\n");
}

// The log file must not get the number of stderr, and with it the console output.
TEST_F(LogTest, StderrIsClosed) {
  config_.console = true;
  const int saved = dup(STDERR_FILENO);
  close(STDERR_FILENO);
  EXPECT_EQ(detail::write_stderr("text"), 0U);
  EXPECT_TRUE(init(config_, named("log")));
  GSTACK_LOG(core, info, "once");
  const Lines lines = finish();
  dup2(saved, STDERR_FILENO);
  close(saved);
  EXPECT_EQ(lines, Lines{"[slot -] [CORE] [I] once"});
}

// Without a free descriptor, as without /proc, stderr cannot be opened again.
TEST(Console, StderrCannotBeOpenedAgain) {
  const std::string text(5000, 'x');
  const auto write_without_descriptors = [&text] {
    rlimit before{};
    EXPECT_EQ(getrlimit(RLIMIT_NOFILE, &before), 0);
    const rlimit none{.rlim_cur = 3, .rlim_max = before.rlim_max};
    EXPECT_EQ(setrlimit(RLIMIT_NOFILE, &none), 0);
    const size_t written = detail::write_stderr(text);
    EXPECT_EQ(setrlimit(RLIMIT_NOFILE, &before), 0);
    return written;
  };
  {
    const RedirectedStderr pipe;
    EXPECT_EQ(write_without_descriptors(), 4096U);
    EXPECT_EQ(write_without_descriptors(), 0U);
  }
  {
    const RedirectedStderr socket(Reader::socket);
    EXPECT_EQ(write_without_descriptors(), text.size());
  }
  // Nothing tells how much a terminal takes. Better no text than a log thread that waits.
  const RedirectedStderr terminal(Reader::terminal);
  EXPECT_EQ(write_without_descriptors(), 0U);
}

// As after su: only the way over the controlling terminal is left, if stderr is that terminal.
TEST(ConsoleDeathTest, TerminalOfAnotherUser) {
  {
    const RedirectedStderr terminal(Reader::terminal);
    unsigned device = 0;
    if (ioctl(STDERR_FILENO, TIOCGDEV, &device) != 0 && errno == ENOSYS) {
      GTEST_SKIP() << "qemu-user does not implement TIOCGDEV";  // every kernel does
    }
  }
  EXPECT_EXIT(
      {
        alarm(20);
        setsid();
        const RedirectedStderr terminal(Reader::terminal);
        if (ioctl(STDERR_FILENO, TIOCSCTTY, 0) != 0 || fchmod(STDERR_FILENO, 0) != 0) _exit(1);
        if (detail::write_stderr("text\n") != 5 || terminal.read_some() != "text\r\n") _exit(2);
        {
          const RedirectedStderr other(Reader::terminal);
          // Root may open it.
          if (fchmod(STDERR_FILENO, 0) != 0 ||
              detail::write_stderr("text\n") != (geteuid() == 0 ? 5 : 0)) {
            _exit(3);
          }
        }
        if (!terminal.read_some(0).empty()) _exit(4);
        const std::string much(size_t{1} << 20, 'x');
        _exit(detail::write_stderr(much) < much.size() ? 0 : 5);
      },
      testing::ExitedWithCode(0), "");
}

TEST_F(LogTest, StartsAgainAfterShutdown) {
  ASSERT_TRUE(init(config_, named("log")));
  EXPECT_EQ(init(config_, named("log")).error().code, Errc::invalid_state);
  GSTACK_LOG(gnb, info, "first");
  shutdown();
  shutdown();
  GSTACK_LOG(gnb, info, "between");  // waits in the ring
  ASSERT_TRUE(init(config_, named("log")));
  GSTACK_LOG(gnb, info, "second");
  EXPECT_EQ(finish(), (Lines{"[slot -] [GNB] [I] first", "[slot -] [GNB] [I] between",
                             "[slot -] [GNB] [I] second"}));
}

TEST_F(LogTest, InvalidConfiguration) {
  Config bad = config_;
  bad.path = (dir_ / "missing/gnb.log").string();
  const Result<void> r = init(bad, named("log"));
  ASSERT_FALSE(r);
  EXPECT_EQ(r.error().code, Errc::io_error);
  EXPECT_EQ(r.error().message, "log: cannot open " + bad.path + ": No such file or directory");
  EXPECT_EQ(init(config_, named("a name of 16 chr")).error().code, Errc::invalid_argument);
  EXPECT_TRUE(init(config_, named("log")));  // nothing was left behind
}

// /dev/full accepts the open and fails every write with ENOSPC.
TEST_F(LogTest, FailedWriteIsReportedOnce) {
  config_.path = "/dev/full";
  testing::internal::CaptureStderr();
  ASSERT_TRUE(init(config_, named("log")));
  for (int i = 0; i < 3; ++i) {
    GSTACK_LOG(gnb, info, "lost");
    usleep(30'000);
  }
  shutdown();
  EXPECT_EQ(testing::internal::GetCapturedStderr(),
            "error: log: /dev/full: cannot write, messages are lost: No space left on device\n");
}

// fmt sees a width that is an argument only when it formats.
TEST_F(LogTest, FormatErrorCostsOneMessage) {
  ASSERT_TRUE(init(config_, named("log")));
  GSTACK_LOG(rrc, info, "[{:{}}]", 7, 3);
  GSTACK_LOG(rrc, error, "[{:{}}]", 7, -5);
  GSTACK_LOG(rrc, info, "next");
  EXPECT_EQ(finish(), (Lines{"[slot -] [RRC] [I] [  7]",
                             "[slot -] [RRC] [E] log message without its arguments "
                             "error=\"negative width\" format=\"[{:{}}]\"",
                             "[slot -] [RRC] [I] next"}));
}

TEST_F(LogTest, DefaultsWriteInfoToTheConsole) {
  const Config defaults;
  EXPECT_TRUE(defaults.console);
  EXPECT_EQ(defaults.path, "");
  EXPECT_EQ(defaults.levels, detail::all_modules(Level::info));
}

// --- Fatal errors -----------------------------------------------------------------------------

class LogFatalDeathTest : public LogTest {
 protected:
  // First in a process that is about to abort: ends a hanging one, and keeps the crash handler of
  // the system, which can take seconds, out of the way.
  static void expect_abort() {
    alarm(20);
    prctl(PR_SET_DUMPABLE, 0);
  }
  void start_all() const {
    ASSERT_TRUE(trace::init({.dir = dir_.string(), .ring_mib = 1}, named("trace")));
    ASSERT_TRUE(init(config_, named("log")));
  }
  size_t trace_files() const {
    size_t n = 0;
    for (const auto& entry : fs::directory_iterator(dir_)) {
      n += entry.path().string().ends_with("-fatal.bin") ? 1U : 0U;
    }
    return n;
  }
};

TEST_F(LogFatalDeathTest, AssertWritesLogAndTraceFirst) {
  EXPECT_EXIT(
      {
        expect_abort();
        start_all();
        run_in_thread(named("ran-slot"), [] {
          const rt::RtScope guard;  // the handler is exempt
          set_slot({0, 100, 3});
          GSTACK_LOG(mac, info, "last words");
          GSTACK_ASSERT(1 + 1 == 3);
        });
      },
      testing::KilledBySignal(SIGABRT), R"(log_test\.cpp:[0-9]+: fatal: 1 \+ 1 == 3)");
  const Lines lines = read_lines(config_.path);
  ASSERT_EQ(lines.size(), 2U);
  EXPECT_EQ(without_time(lines[0]), "[slot 100.3] [MAC] [I] last words");
  EXPECT_TRUE(std::regex_match(
      without_time(lines[1]),
      std::regex(R"(\[slot 100\.3\] \[COMMON\] \[F\] fatal thread=ran-slot at=.*log_test\.cpp:\d+ )"
                 R"(what=1 \+ 1 == 3)")))
      << lines[1];
  EXPECT_EQ(trace_files(), 1U);
}

// Threads that fail together: one message and one file, and no thread ends the process before.
TEST_F(LogFatalDeathTest, SeveralThreadsFail) {
  EXPECT_EXIT(
      {
        expect_abort();
        start_all();
        std::vector<std::thread> threads;
        threads.reserve(32);
        for (int i = 0; i < 32; ++i) {
          threads.emplace_back([] { GSTACK_ASSERT(false && "together"); });
        }
        for (std::thread& t : threads) t.join();
      },
      testing::KilledBySignal(SIGABRT), "together");
  const Lines lines = read_lines(config_.path);
  ASSERT_EQ(lines.size(), 1U);
  EXPECT_NE(lines[0].find("[F] fatal thread="), std::string::npos);
  EXPECT_EQ(trace_files(), 1U);
}

// The failure is in the log thread itself: it must not wait for itself.
TEST_F(LogFatalDeathTest, LogThreadFails) {
  static constexpr detail::Site kSite{Module::gnb, Level::info, "",
                                      [](const detail::Record&) -> std::string {
                                        GSTACK_ASSERT(false && "while formatting");
                                        return {};
                                      }};
  testing::internal::CaptureStdout();
  EXPECT_EXIT(
      {
        expect_abort();
        dup2(STDOUT_FILENO, STDERR_FILENO);  // to look for what must not be there
        start_all();
        detail::Message<>::write(kSite);
        pause();
      },
      testing::KilledBySignal(SIGABRT), "");
  const std::string output = testing::internal::GetCapturedStdout();
  EXPECT_NE(output.find("fatal: false && \"while formatting\""), std::string::npos) << output;
  EXPECT_EQ(output.find("does not answer"), std::string::npos) << output;
  EXPECT_EQ(trace_files(), 1U);
}

class UnreadConsoleDeathTest : public LogFatalDeathTest,
                               public testing::WithParamInterface<Reader> {};
INSTANTIATE_TEST_SUITE_P(Readers, UnreadConsoleDeathTest, kReaders, reader_name);

TEST_P(UnreadConsoleDeathTest, AssertEndsTheProcess) {
  config_.console = true;
  EXPECT_EXIT(
      {
        expect_abort();
        const RedirectedStderr console(GetParam());
        start_all();
        log_many(config_.path);
        for (int n = kMany; n < kMany + 200; ++n) log_numbered(n);
        alarm(10);  // the handler allows itself 6 s, when nothing answers
        GSTACK_ASSERT(false && "unread");
      },
      testing::KilledBySignal(SIGABRT), "");
  const Lines lines = read_lines(config_.path);
  ASSERT_EQ(lines.size(), size_t{kMany} + 201);
  EXPECT_NE(lines.back().find("[F] fatal thread="), std::string::npos);
  EXPECT_EQ(trace_files(), 1U);
}

// The message needs no heap, so it has a limit.
TEST_F(LogFatalDeathTest, LongMessageIsCut) {
  testing::internal::CaptureStdout();
  EXPECT_EXIT(
      {
        expect_abort();
        dup2(STDOUT_FILENO, STDERR_FILENO);
        ASSERT_TRUE(init(config_, named("log")));
        fatal("file.cpp", 7, std::string(5000, 'x').c_str());
      },
      testing::KilledBySignal(SIGABRT), "");
  const std::string start = "file.cpp:7: fatal: ";
  EXPECT_EQ(testing::internal::GetCapturedStdout(),
            start + std::string(1023 - start.size(), 'x') + "\n");
}

// The log file is a pipe that nobody reads, like a dead disk, so the first failure takes its 2 s.
// The second one must leave it that time, whatever signals arrive.
TEST_F(LogFatalDeathTest, SignalDoesNotEndTheWait) {
  ASSERT_EQ(mkfifo(config_.path.c_str(), S_IRUSR | S_IWUSR), 0);
  testing::internal::CaptureStdout();
  EXPECT_EXIT(
      {
        expect_abort();
        dup2(STDOUT_FILENO, STDERR_FILENO);
        const int unread = open(config_.path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        ASSERT_EQ(fcntl(unread, F_SETPIPE_SZ, 4096), 4096);
        start_all();
        for (int n = 0; n < 200; ++n) log_numbered(n);
        struct sigaction action {};
        action.sa_handler = [](int) {};
        ASSERT_EQ(sigaction(SIGUSR1, &action, nullptr), 0);
        std::thread first([] { GSTACK_ASSERT(false && "first"); });
        usleep(200'000);
        std::thread second([] { GSTACK_ASSERT(false && "second"); });
        for (int i = 0; i < 10; ++i) {
          usleep(50'000);
          pthread_kill(second.native_handle(), SIGUSR1);
        }
        first.join();
      },
      testing::KilledBySignal(SIGABRT), "");
  const std::string output = testing::internal::GetCapturedStdout();
  EXPECT_NE(output.find("fatal: false && \"second\""), std::string::npos) << output;
  EXPECT_NE(output.find("does not answer"), std::string::npos) << output;
  EXPECT_EQ(trace_files(), 1U);
}

// shutdown() at every moment of another thread's failure. Whoever comes first, nothing is used
// after it was freed (ASan), nobody waits for a log thread that is gone, and the failure ends the
// process.
TEST_F(LogFatalDeathTest, FailureDuringShutdown) {
  testing::internal::CaptureStdout();
  for (int64_t delay_us = 0; delay_us < 300; delay_us += 6) {
    EXPECT_EXIT(
        {
          expect_abort();
          dup2(STDOUT_FILENO, STDERR_FILENO);  // to look for what must not be there
          ASSERT_TRUE(init(config_, named("log")));
          std::atomic<bool> fails{false};
          std::thread failing([&] {
            fails.store(true);
            GSTACK_ASSERT(false && "at the end");
          });
          while (!fails.load()) {
          }
          const uint64_t start = arch::ticks();
          while (arch::ticks_to_ns(arch::ticks() - start) < delay_us * 1000) {
          }
          shutdown();
          failing.join();
        },
        testing::KilledBySignal(SIGABRT), "");
  }
  const std::string output = testing::internal::GetCapturedStdout();
  EXPECT_NE(output.find("at the end"), std::string::npos);
  EXPECT_EQ(output.find("does not answer"), std::string::npos) << output;
}

// main() returns without any shutdown().
TEST_F(LogFatalDeathTest, EndOfTheProcess) {
  EXPECT_EXIT(
      {
        alarm(20);
        start_all();
        ASSERT_TRUE(metrics::start(
            {.jsonl_path = (dir_ / "m.jsonl").string(), .socket_path = {}, .period_ms = 3'600'000},
            named("metrics")));
        GSTACK_LOG(core, error, "cannot start");
        trace::dump_and_wait("the_end", 20'000'000'000);
        usleep(50'000);  // now all three threads sleep, and only shutdown() wakes them
        std::exit(7);    // NOLINT(concurrency-mt-unsafe): what a return from main() does
      },
      testing::ExitedWithCode(7), "");
  const Lines lines = read_lines(config_.path);
  ASSERT_EQ(lines.size(), 1U);
  EXPECT_EQ(without_time(lines[0]), "[slot -] [CORE] [E] cannot start");
  EXPECT_EQ(read_lines(dir_ / "m.jsonl").size(), 1U);
  size_t files = 0;
  for (const auto& entry : fs::directory_iterator(dir_)) {
    files += entry.path().string().ends_with("-the_end.bin") ? 1U : 0U;
  }
  EXPECT_EQ(files, 1U);
}

// Constructed before and destroyed after everything of the log module.
struct LastObject {
  LastObject() = default;
  LastObject(const LastObject&) = delete;
  LastObject& operator=(const LastObject&) = delete;
  ~LastObject() { GSTACK_ASSERT(!fails); }
  bool fails = false;
};
[[gnu::init_priority(101)]] LastObject last_object;

// The log thread is gone then, and nobody may wait for it.
TEST_F(LogFatalDeathTest, FailureAfterTheEndOfTheLog) {
  testing::internal::CaptureStdout();
  EXPECT_EXIT(
      {
        expect_abort();
        dup2(STDOUT_FILENO, STDERR_FILENO);  // to look for what must not be there
        ASSERT_TRUE(init(config_, named("log")));
        last_object.fails = true;
        std::exit(7);  // NOLINT(concurrency-mt-unsafe): what a return from main() does
      },
      testing::KilledBySignal(SIGABRT), "");
  const std::string output = testing::internal::GetCapturedStdout();
  EXPECT_NE(output.find("fatal: !fails"), std::string::npos) << output;
  EXPECT_EQ(output.find("does not answer"), std::string::npos) << output;
}

TEST_F(LogFatalDeathTest, HandlerEndsWithTheLog) {
  EXPECT_EXIT(
      {
        expect_abort();
        ASSERT_TRUE(init(config_, named("log")));
        shutdown();
        GSTACK_ASSERT(false && "after");
      },
      testing::KilledBySignal(SIGABRT), "fatal: false && \"after\"");
  EXPECT_TRUE(read_lines(config_.path).empty());
}

}  // namespace
}  // namespace gstack::log
