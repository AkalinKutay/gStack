#include "ran/up/ul_per.h"

#include <algorithm>
#include <array>
#include <cstddef>

namespace gstack::ran::up {
namespace {

constexpr std::array<uint64_t, 10> kPowersOf10{
    1, 10, 100, 1'000, 10'000, 100'000, 1'000'000, 10'000'000, 100'000'000, 1'000'000'000};

// pERExponent is 0 to 9 with an extension marker (TS 38.413 V17.15.0 9.4.5). With more than 9 one
// lost SDU is too much in any window, as it is with 9.
uint64_t inverse(uint8_t exponent) noexcept {
  return kPowersOf10[std::min<size_t>(exponent, kPowersOf10.size() - 1)];
}

}  // namespace

void UlPerMonitor::open(const UlPerTarget& target, bool rlc_am, uint16_t epoch,
                        uint64_t now_us) noexcept {
  *this = {};
  target_ = target;
  rlc_am_ = rlc_am;
  epoch_ = epoch;
  start_window(now_us);
}

void UlPerMonitor::reconfigure(const UlPerTarget& target, uint64_t now_us) noexcept {
  if (target.scalar == target_.scalar && target.exponent == target_.exponent &&
      target.averaging_ms == target_.averaging_ms) {
    return;
  }
  target_ = target;
  good_windows_ = 0;
  start_window(now_us);
}

UlPerMonitor::Change UlPerMonitor::tick(uint64_t now_us) noexcept {
  if (target_.averaging_ms == 0 || now_us < window_end_us_) {
    return Change::None;
  }
  const uint64_t sent = uint64_t{received_} + lost_;
  const bool kept = lost_ * inverse(target_.exponent) <= target_.scalar * sent;
  start_window(now_us);
  if (sent == 0) {
    return Change::None;
  }
  if (!kept) {
    good_windows_ = 0;
    const bool news = fulfilled_;
    fulfilled_ = false;
    return news ? Change::NotFulfilled : Change::None;
  }
  if (!fulfilled_ && ++good_windows_ == 2) {
    good_windows_ = 0;
    fulfilled_ = true;
    return Change::Fulfilled;
  }
  return Change::None;
}

void UlPerMonitor::start_window(uint64_t now_us) noexcept {
  received_ = lost_ = 0;
  window_end_us_ = now_us + uint64_t{target_.averaging_ms} * 1000;
}

}  // namespace gstack::ran::up
