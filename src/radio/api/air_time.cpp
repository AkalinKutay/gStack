#include "radio/api/air_time.h"

#include <time.h>

#include <atomic>
#include <cstdint>

namespace gstack::radio {
namespace {

constexpr int64_t kStartLeadNs = 1'000'000;

}  // namespace

int64_t monotonic_ns() noexcept {
  timespec now{};
  clock_gettime(CLOCK_MONOTONIC, &now);
  return int64_t{now.tv_sec} * 1'000'000'000 + now.tv_nsec;
}

SampleTime AirTime::begin(SampleTime first, uint32_t step) noexcept {
  const int64_t now = monotonic_ns();
  int64_t zero = kUnset;
  if (zero_ns_.compare_exchange_strong(zero, now + kStartLeadNs - ratio_.to_ns(first),
                                       std::memory_order_acq_rel, std::memory_order_acquire)) {
    return first;
  }
  if (zero + ratio_.to_ns(first) >= now) return first;
  const SampleTime earliest = ratio_.to_samples(now + kStartLeadNs - zero) + 1;
  const int64_t steps = (earliest - first + step - 1) / step;
  return first + steps * step;
}

}  // namespace gstack::radio
