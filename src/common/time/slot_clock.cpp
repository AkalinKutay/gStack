#include "common/time/slot_clock.h"

#include <time.h>

#include <algorithm>
#include <limits>
#include <numeric>

namespace gstack {
namespace {

constexpr int64_t kNsPerSecond = 1'000'000'000;
constexpr uint32_t kSlotsPerSecond = 2000;

__extension__ using int128 = __int128;

// a * b / c rounded down; c > 0. The product needs more than 64 bits after 200 s at 46.08 MS/s.
int64_t mul_div_floor(int64_t a, int64_t b, int64_t c) noexcept {
  const int128 product = int128{a} * b;
  const int128 quotient = product / c;
  return static_cast<int64_t>(product % c < 0 ? quotient - 1 : quotient);
}

int64_t monotonic_ns() noexcept {
  timespec ts{};
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return int64_t{ts.tv_sec} * kNsPerSecond + ts.tv_nsec;
}

}  // namespace

SampleRatio::SampleRatio(uint32_t sample_rate_hz) noexcept {
  GSTACK_ASSERT(sample_rate_hz > 0);
  const int64_t divisor = std::gcd(kNsPerSecond, int64_t{sample_rate_hz});
  ns_ = kNsPerSecond / divisor;
  samples_ = int64_t{sample_rate_hz} / divisor;
}

int64_t SampleRatio::to_ns(SampleTime samples) const noexcept {
  return mul_div_floor(samples, ns_, samples_);
}

SampleTime SampleRatio::to_samples(int64_t ns) const noexcept {
  return mul_div_floor(ns, samples_, ns_);
}

OffsetFilter::OffsetFilter() noexcept { min_.fill(std::numeric_limits<int64_t>::max()); }

int64_t OffsetFilter::add(int64_t now_ns, int64_t offset_ns) noexcept {
  const int64_t bucket = now_ns / kBucketNs;
  for (int64_t b = std::max(bucket_, bucket - kBuckets) + 1; b <= bucket; ++b) {
    min_[static_cast<size_t>(b % kBuckets)] = std::numeric_limits<int64_t>::max();
  }
  bucket_ = bucket;
  int64_t& current = min_[static_cast<size_t>(bucket % kBuckets)];
  current = std::min(current, offset_ns);
  return *std::min_element(min_.begin(), min_.end());
}

SlotClock::SlotClock(Mode mode, uint32_t sample_rate_hz, uint32_t slot_samples,
                     int64_t delivery_delay_ns) noexcept
    : mode_(mode),
      slot_samples_(slot_samples),
      ratio_(sample_rate_hz),
      delivery_delay_ns_(delivery_delay_ns),
      published_(mode == Mode::realtime ? monotonic_ns() : 0) {
  GSTACK_ASSERT(uint64_t{slot_samples} * kSlotsPerSecond == sample_rate_hz);
  GSTACK_ASSERT(delivery_delay_ns >= 0);
}

void SlotClock::observe(SampleTime end) noexcept {
  if (mode_ == Mode::stepped) {
    published_.store(end, std::memory_order_release);
    return;
  }
  const int64_t now = monotonic_ns();
  const int64_t offset = filter_.add(now, now - ratio_.to_ns(end)) - delivery_delay_ns_;
  if (offset != published_.load(std::memory_order_relaxed)) {
    published_.store(offset, std::memory_order_release);
  }
}

int64_t SlotClock::now_ns() const noexcept {
  return mode_ == Mode::realtime ? monotonic_ns()
                                 : ratio_.to_ns(published_.load(std::memory_order_acquire));
}

SampleTime SlotClock::sample_now() const noexcept {
  const int64_t published = published_.load(std::memory_order_acquire);
  // Stepped mode returns the observed sample itself; the way through ns would lose up to one.
  return mode_ == Mode::realtime ? ratio_.to_samples(monotonic_ns() - published) : published;
}

int64_t SlotClock::mono_at(SampleTime t) const noexcept {
  const int64_t offset = mode_ == Mode::realtime ? published_.load(std::memory_order_acquire) : 0;
  return offset + ratio_.to_ns(t);
}

int64_t SlotClock::slot_start_ns(int64_t slot_count) const noexcept {
  return mono_at(slot_start_sample(slot_count, slot_samples_));
}

}  // namespace gstack
