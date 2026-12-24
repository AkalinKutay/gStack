#include "common/metrics/metrics.h"

#include <gtest/gtest.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "common/metrics/registry.h"
#include "common/rt/guard.h"
#include "common/rt/thread.h"
#include "tests/common/rt_guard/require.h"

GSTACK_REQUIRE_RT_GUARD();

namespace gstack::metrics {
namespace {

namespace fs = std::filesystem;

rt::ThreadSpec named(std::string name) {
  rt::ThreadSpec spec;
  spec.name = std::move(name);
  return spec;
}

TEST(Metrics, SameNameAndLabelGiveTheSameObject) {
  Counter& a = counter("same", "x");
  EXPECT_EQ(&a, &counter(std::string("same"), std::string("x")));
  EXPECT_NE(&a, &counter("same"));
  EXPECT_NE(&a, &counter("same", "y"));
  EXPECT_NE(&a, &counter("other", "x"));
  EXPECT_EQ(&gauge("same", "x"), &gauge("same", "x"));
  EXPECT_NE(&gauge("same", "x"), &gauge("same", "y"));
  EXPECT_EQ(&histogram("same", "x"), &histogram("same", "x"));
  EXPECT_NE(&histogram("same", "x"), &histogram("same", "y"));
}

// More threads than fit side by side, so that indices are used again, and threads that share cell
// 0.
TEST(Metrics, NothingIsLostBetweenThreads) {
  constexpr uint64_t kPerThread = 20'000;
  Counter& total = counter("threads_total");
  Histogram& values = histogram("threads_us");
  const auto count = [](void*, const std::atomic<bool>&) noexcept {
    static Counter& c = counter("threads_total");
    static Histogram& h = histogram("threads_us");
    const rt::RtScope guard;
    for (uint64_t i = 0; i < kPerThread; ++i) {
      c.add();
      c.add(2);
      h.record(i);
    }
  };
  const std::atomic<bool> never{false};
  uint64_t threads = 0;
  for (int round = 0; round < 6; ++round) {
    std::vector<rt::Thread> own;
    std::vector<std::thread> foreign;
    for (int i = 0; i < 8; ++i, ++threads) {
      auto thread = rt::Thread::start(named("count"), count, nullptr);
      ASSERT_TRUE(thread);
      own.push_back(std::move(thread).value());
    }
    for (int i = 0; i < 4; ++i, ++threads) {
      foreign.emplace_back([&] { count(nullptr, never); });
    }
    own.clear();
    for (std::thread& t : foreign) t.join();
  }
  EXPECT_EQ(total.value(), threads * kPerThread * 3);
  const Histogram::Snapshot s = values.snapshot();
  EXPECT_EQ(s.count, threads * kPerThread);
  EXPECT_EQ(s.sum, threads * (kPerThread * (kPerThread - 1) / 2));
  EXPECT_EQ(s.max, kPerThread - 1);
  EXPECT_EQ(s.buckets[0], threads);         // 0
  EXPECT_EQ(s.buckets[1], threads);         // 1
  EXPECT_EQ(s.buckets[10], threads * 512);  // 512 ... 1023
  EXPECT_EQ(s.buckets[15], threads * (kPerThread - 16'384));
}

TEST(Metrics, HistogramBuckets) {
  const std::vector<std::pair<uint64_t, size_t>> expected = {{0, 0},
                                                             {1, 1},
                                                             {2, 2},
                                                             {3, 2},
                                                             {4, 3},
                                                             {7, 3},
                                                             {8, 4},
                                                             {255, 8},
                                                             {256, 9},
                                                             {(uint64_t{1} << 62) - 1, 62},
                                                             {uint64_t{1} << 62, 63},
                                                             {UINT64_MAX, 63}};
  for (const auto& [value, bucket] : expected) {
    EXPECT_EQ(Histogram::bucket(value), bucket) << value;
    EXPECT_LE(value, Histogram::upper_bound(bucket));
    if (bucket > 0) {
      EXPECT_GT(value, Histogram::upper_bound(bucket - 1));
    }
  }
  Histogram h;
  h.record(7);
  h.record(3);
  EXPECT_EQ(h.snapshot().max, 7U);
}

TEST(Metrics, LastGaugeValueStays) {
  Gauge g;
  EXPECT_EQ(g.value(), 0.0);
  const rt::RtScope guard;
  g.set(2.5);
  g.set(-1.0);
  EXPECT_EQ(g.value(), -1.0);
}

// Written by hand after RFC 8259.
TEST(Metrics, JsonLine) {
  detail::Registry r;
  EXPECT_EQ(detail::to_json(r, 5),
            "{\"time_ms\":5,\"counters\":{},\"gauges\":{},"
            "\"histograms\":{}}\n");

  r.counters["slot_lost_tx"][""] = std::make_unique<Counter>();
  r.counters["log_dropped"]["l1-worker/0"] = std::make_unique<Counter>();
  r.counters["log_dropped"]["a\"b\\c\n\x01"] = std::make_unique<Counter>();
  r.counters["log_dropped"]["l1-worker/0"]->add(UINT64_MAX);
  r.gauges["freq_mhz"]["0"] = std::make_unique<Gauge>();
  r.gauges["freq_mhz"]["1"] = std::make_unique<Gauge>();
  r.gauges["freq_mhz"]["2"] = std::make_unique<Gauge>();
  r.gauges["freq_mhz"]["0"]->set(2100.5);
  r.gauges["freq_mhz"]["1"]->set(std::numeric_limits<double>::quiet_NaN());
  r.gauges["freq_mhz"]["2"]->set(-std::numeric_limits<double>::infinity());
  r.histograms["stage_us"]["mac"] = std::make_unique<Histogram>();
  r.histograms["stage_us"]["rlc"] = std::make_unique<Histogram>();
  for (const uint64_t v : {0U, 1U, 5U, 6U, 100U}) r.histograms["stage_us"]["mac"]->record(v);
  EXPECT_EQ(detail::to_json(r, 1'766'480'422'123),
            "{\"time_ms\":1766480422123,"
            "\"counters\":{\"log_dropped\":{\"a\\\"b\\\\c\\u000a\\u0001\":0,"
            "\"l1-worker/0\":18446744073709551615},\"slot_lost_tx\":{\"\":0}},"
            "\"gauges\":{\"freq_mhz\":{\"0\":2100.5,\"1\":null,\"2\":null}},"
            "\"histograms\":{\"stage_us\":{"
            "\"mac\":{\"count\":5,\"sum\":112,\"max\":100,"
            "\"buckets\":[[0,1],[1,1],[7,2],[127,1]]},"
            "\"rlc\":{\"count\":0,\"sum\":0,\"max\":0,\"buckets\":[]}}}}\n");
}

class Client {
 public:
  explicit Client(const std::string& path) : fd_(socket(AF_UNIX, SOCK_STREAM, 0)) {
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    path.copy(address.sun_path, sizeof(address.sun_path) - 1);
    connected_ = connect(fd_, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0;
  }
  Client(const Client&) = delete;
  Client& operator=(const Client&) = delete;
  ~Client() { close(fd_); }

  bool connected() const { return connected_; }

  // Reads until there are `lines` line feeds, or to the end of the stream.
  std::string read_lines(int64_t lines) {
    std::string text;
    std::vector<char> chunk(1 << 16);
    pollfd ready{.fd = fd_, .events = POLLIN, .revents = 0};
    while (std::count(text.begin(), text.end(), '\n') < lines && poll(&ready, 1, 20'000) == 1) {
      const ssize_t n = read(fd_, chunk.data(), chunk.size());
      if (n <= 0) break;
      text.append(chunk.data(), static_cast<size_t>(n));
    }
    return text;
  }

 private:
  int fd_;
  bool connected_ = false;
};

class CollectorTest : public testing::Test {
 protected:
  void SetUp() override {
    std::string pattern = (fs::temp_directory_path() / "gstack-metrics-XXXXXX").string();
    ASSERT_NE(mkdtemp(pattern.data()), nullptr);
    dir_ = pattern;
  }
  void TearDown() override {
    shutdown();
    fs::remove_all(dir_);
  }
  std::string path(const char* name) const { return (dir_ / name).string(); }
  static std::vector<std::string> lines(const std::string& path) {
    std::ifstream file(path);
    std::vector<std::string> all;
    for (std::string line; std::getline(file, line);) all.push_back(line);
    return all;
  }

  fs::path dir_;
};

TEST_F(CollectorTest, FileGetsOneLinePerPeriodAndOneAtTheEnd) {
  std::ofstream(path("m.jsonl")) << "{\"earlier\":\"run\"}\n";
  Counter& c = counter("file_total");
  c.add(3);
  const int64_t start_ms = time(nullptr) * int64_t{1000};
  ASSERT_TRUE(start({.jsonl_path = path("m.jsonl"), .socket_path = {}, .period_ms = 200},
                    named("metrics")));
  usleep(700'000);
  c.add(4);
  shutdown();
  const std::vector<std::string> all = lines(path("m.jsonl"));
  ASSERT_GE(all.size(), 3U);
  EXPECT_LE(all.size(), 1U + 4U);  // at most three periods, the last line, the earlier one
  EXPECT_EQ(all[0], "{\"earlier\":\"run\"}");
  EXPECT_NE(all[1].find("\"file_total\":{\"\":3}"), std::string::npos);
  EXPECT_NE(all.back().find("\"file_total\":{\"\":7}"), std::string::npos);
  int64_t last_ms = start_ms;
  for (size_t i = 1; i < all.size(); ++i) {
    ASSERT_TRUE(all[i].starts_with("{\"time_ms\":")) << all[i];
    ASSERT_TRUE(all[i].ends_with("}}}") || all[i].ends_with("{}}")) << all[i];
    const int64_t ms = std::stoll(all[i].substr(11));
    EXPECT_GE(ms, last_ms);
    last_ms = ms;
  }
}

TEST_F(CollectorTest, EveryClientOfTheSocketGetsTheLines) {
  counter("socket_total").add(9);
  const std::string socket_path = path("m.sock");
  ASSERT_TRUE(
      start({.jsonl_path = {}, .socket_path = socket_path, .period_ms = 20}, named("metrics")));
  Client first(socket_path);
  ASSERT_TRUE(first.connected());
  {
    Client second(socket_path);
    ASSERT_TRUE(second.connected());
    EXPECT_NE(second.read_lines(1).find("\"socket_total\":{\"\":9}"), std::string::npos);
  }  // a client that leaves does not disturb the others
  const std::string text = first.read_lines(5);
  EXPECT_TRUE(text.starts_with("{\"time_ms\":"));
  EXPECT_GE(std::count(text.begin(), text.end(), '\n'), 5);
  shutdown();
  EXPECT_TRUE(first.read_lines(INT64_MAX).ends_with("}\n"));  // ends with the stream
  EXPECT_FALSE(fs::exists(socket_path));
}

// The stream ends for it, maybe inside a line. The lines before are whole.
TEST_F(CollectorTest, SlowClientIsDisconnected) {
  counter("slow_total", std::string(60'000, 'x'));  // some lines fill the socket buffer
  const std::string socket_path = path("m.sock");
  ASSERT_TRUE(start({.jsonl_path = path("m.jsonl"), .socket_path = socket_path, .period_ms = 5},
                    named("metrics")));
  Client slow(socket_path);
  ASSERT_TRUE(slow.connected());
  usleep(500'000);
  std::istringstream text(slow.read_lines(INT64_MAX));  // to the end; the collector still runs
  const std::vector<std::string> sent = lines(path("m.jsonl"));
  size_t received = 0;
  for (std::string line; std::getline(text, line) && !text.eof(); ++received) {
    ASSERT_LT(received, sent.size());
    EXPECT_NE(std::find(sent.begin(), sent.end(), line), sent.end());
  }
  EXPECT_GE(received, 1U);
  EXPECT_LT(received, sent.size());
}

TEST_F(CollectorTest, SocketPathInUse) {
  const std::string socket_path = path("m.sock");
  const Config config{.jsonl_path = {}, .socket_path = socket_path, .period_ms = 1000};
  // Left behind by a process that was killed.
  {
    const int old = socket(AF_UNIX, SOCK_STREAM, 0);
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    socket_path.copy(address.sun_path, sizeof(address.sun_path) - 1);
    ASSERT_EQ(bind(old, reinterpret_cast<const sockaddr*>(&address), sizeof(address)), 0);

    ASSERT_EQ(listen(old, 1), 0);
    EXPECT_EQ(start(config, named("metrics")).error().code, Errc::no_resource);  // still alive
    // Alive, but too busy to accept.
    std::vector<int> waiting;
    do {
      waiting.push_back(socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0));
    } while (
        connect(waiting.back(), reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0);
    EXPECT_EQ(errno, EAGAIN);
    EXPECT_EQ(start(config, named("metrics")).error().code, Errc::no_resource);
    EXPECT_TRUE(fs::exists(socket_path));
    for (const int fd : waiting) close(fd);
    close(old);
  }
  ASSERT_TRUE(start(config, named("metrics")));
  EXPECT_TRUE(Client(socket_path).connected());
  shutdown();

  std::ofstream(socket_path) << "a file of the user";
  EXPECT_EQ(start(config, named("metrics")).error().code, Errc::invalid_argument);
  EXPECT_EQ(lines(socket_path), std::vector<std::string>{"a file of the user"});
}

TEST_F(CollectorTest, NoOutputNoThread) {
  ASSERT_TRUE(start({}, named("metrics")));
  EXPECT_TRUE(start({.jsonl_path = path("m"), .socket_path = {}, .period_ms = 1000},
                    named("metrics")));  // it was not running
}

TEST_F(CollectorTest, InvalidConfiguration) {
  EXPECT_EQ(start({.jsonl_path = path("m"), .socket_path = {}, .period_ms = 0}, named("metrics"))
                .error()
                .code,
            Errc::invalid_argument);
  const Result<void> no_directory =
      start({.jsonl_path = path("missing/m"), .socket_path = {}, .period_ms = 1}, named("metrics"));
  ASSERT_FALSE(no_directory);
  EXPECT_EQ(no_directory.error().code, Errc::io_error);
  EXPECT_EQ(no_directory.error().message,
            "metrics: " + path("missing/m") + ": cannot open: No such file or directory");
  EXPECT_EQ(
      start({.jsonl_path = {}, .socket_path = path(std::string(108, 's').c_str()), .period_ms = 1},
            named("metrics"))
          .error()
          .code,
      Errc::invalid_argument);

  // A failed start leaves nothing behind.
  const Config good{.jsonl_path = {}, .socket_path = path("s"), .period_ms = 1000};
  EXPECT_EQ(start(good, named("a name of 16 chr")).error().code, Errc::invalid_argument);
  EXPECT_FALSE(fs::exists(path("s")));
  ASSERT_TRUE(start(good, named("metrics")));
  EXPECT_EQ(start(good, named("metrics")).error().code, Errc::invalid_state);
  EXPECT_TRUE(fs::exists(path("s")));
}

}  // namespace
}  // namespace gstack::metrics
