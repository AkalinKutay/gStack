#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "common/result.h"
#include "common/rt/rt_path.h"
#include "common/rt/thread.h"
#include "common/types.h"

// Counters, gauges and histograms that the "metrics" thread writes once per period
// (platform.md 4.5). Take the objects at start-up and keep the references: counter(), gauge() and
// histogram() lock and allocate, the methods of the objects belong to the real-time path.
namespace gstack {
class ConfigNode;
}  // namespace gstack

namespace gstack::metrics {

namespace detail {

// Every rt::Thread has a cell of its own, so a plain addition is enough. Index 0 is shared by all
// other threads. relaxed: the values order nothing.
GSTACK_RT inline void add(std::atomic<uint64_t>& cell, uint8_t thread, uint64_t n) noexcept {
  if (thread == 0) {
    cell.fetch_add(n, std::memory_order_relaxed);
  } else {
    cell.store(cell.load(std::memory_order_relaxed) + n, std::memory_order_relaxed);
  }
}

}  // namespace detail

class Counter {
 public:
  Counter() noexcept = default;
  Counter(const Counter&) = delete;
  Counter& operator=(const Counter&) = delete;

  GSTACK_RT void add(uint64_t n = 1) noexcept {
    const uint8_t thread = rt::thread_index();
    detail::add(cells_[thread].value, thread, n);
  }

  uint64_t value() const noexcept;  // sum over all threads

 private:
  struct alignas(kCacheLine) Cell {
    std::atomic<uint64_t> value{0};
  };
  std::array<Cell, rt::kMaxThreads> cells_;
};

// One value for the whole process; the last writer wins.
class Gauge {
 public:
  Gauge() noexcept = default;
  Gauge(const Gauge&) = delete;
  Gauge& operator=(const Gauge&) = delete;

  GSTACK_RT void set(double value) noexcept { value_.store(value, std::memory_order_relaxed); }

  double value() const noexcept { return value_.load(std::memory_order_relaxed); }

 private:
  alignas(kCacheLine) std::atomic<double> value_{0.0};
};

// Bucket 0 counts the value 0, bucket k the values from 2^(k-1) to 2^k - 1; the last bucket has no
// upper end. Sum and maximum add what the coarse buckets lose.
class Histogram {
 public:
  static constexpr size_t kBuckets = 64;

  struct Snapshot {
    std::array<uint64_t, kBuckets> buckets{};
    uint64_t count = 0, sum = 0, max = 0;
  };

  static constexpr size_t bucket(uint64_t value) noexcept {
    // Not bit_width(): g++ 11 and 13 return different types.
    return std::min(size_t{64} - static_cast<size_t>(std::countl_zero(value)), kBuckets - 1);
  }
  // Largest value of a bucket.
  static constexpr uint64_t upper_bound(size_t bucket) noexcept {
    return bucket < kBuckets - 1 ? (uint64_t{1} << bucket) - 1 : UINT64_MAX;
  }

  Histogram() noexcept = default;
  Histogram(const Histogram&) = delete;
  Histogram& operator=(const Histogram&) = delete;

  GSTACK_RT void record(uint64_t value) noexcept {
    const uint8_t thread = rt::thread_index();
    Cells& cells = cells_[thread];
    detail::add(cells.buckets[bucket(value)], thread, 1);
    detail::add(cells.sum, thread, value);
    uint64_t max = cells.max.load(std::memory_order_relaxed);
    while (value > max && !cells.max.compare_exchange_weak(max, value, std::memory_order_relaxed)) {
    }
  }

  // Values that are recorded meanwhile may be missing in some of the fields.
  Snapshot snapshot() const noexcept;

 private:
  struct alignas(kCacheLine) Cells {
    std::array<std::atomic<uint64_t>, kBuckets> buckets{};
    std::atomic<uint64_t> sum{0}, max{0};
  };
  std::array<Cells, rt::kMaxThreads> cells_;
};

// The same name and label give the same object. Objects live until the process ends.
Counter& counter(std::string_view name, std::string_view label = {});
Gauge& gauge(std::string_view name, std::string_view label = {});
Histogram& histogram(std::string_view name, std::string_view label = {});

struct Config {
  std::string jsonl_path;   // appended to; empty: no file
  std::string socket_path;  // Unix stream socket, every client gets the same lines; empty: none
  uint32_t period_ms = 1000;
};

// The keys of the section `metrics`: jsonl_path, socket_path, period_ms. The values in config are
// the defaults.
void bind(ConfigNode& node, Config& config);

// Starts the thread that writes one line per period, all values counted since the process started.
// Without a file and a socket there is nothing to start.
//   {"time_ms":<Unix time>,
//    "counters":{<name>:{<label>:<value>}},
//    "gauges":{<name>:{<label>:<value>}},                       null: not a finite number
//    "histograms":{<name>:{<label>:{"count":n,"sum":n,"max":n,
//                                   "buckets":[[<upper bound>,n],...]}}}}     without empty buckets
// A client that does not keep up is disconnected.
Result<void> start(const Config& config, const rt::ThreadSpec& collector);

// Writes a last line and ends the thread; without effect if it does not run. The end of the process
// does it as well.
void shutdown() noexcept;

}  // namespace gstack::metrics
