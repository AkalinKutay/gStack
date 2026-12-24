#include "gnb/front_end/radio_monitor.h"

#include <algorithm>

namespace gstack::gnb {

std::string_view to_string(RadioState state) noexcept {
  switch (state) {
    case RadioState::running:
      return "running";
    case RadioState::degraded:
      return "degraded";
    case RadioState::restart:
      return "restart";
  }
  return "?";
}

std::string_view to_string(RestartCause cause) noexcept {
  switch (cause) {
    case RestartCause::none:
      return "none";
    case RestartCause::tx_losses:
      return "tx_losses";
    case RestartCause::no_data:
      return "no_data";
    case RestartCause::rx_late:
      return "rx_late";
    case RestartCause::device_error:
      return "device_error";
    case RestartCause::stream_ended:
      return "stream_ended";
  }
  return "?";
}

bool RadioMonitor::lose_slot(int64_t slot) noexcept {
  size_t at = 0;
  while (at < n_lost_ && lost_[at] > slot) ++at;
  if (at < n_lost_ && lost_[at] == slot) return false;
  if (at == lost_.size()) return true;  // older than all that count
  n_lost_ = std::min(n_lost_ + 1, lost_.size());
  std::copy_backward(lost_.begin() + static_cast<ptrdiff_t>(at),
                     lost_.begin() + static_cast<ptrdiff_t>(n_lost_ - 1),
                     lost_.begin() + static_cast<ptrdiff_t>(n_lost_));
  lost_[at] = slot;
  last_loss_ = std::max(last_loss_, slot);

  // Every group of losses in a row that the new one belongs to.
  for (size_t first = at < kDegradedLosses ? 0 : at - (kDegradedLosses - 1);
       first <= at && first + kDegradedLosses <= n_lost_; ++first) {
    if (lost_[first] - lost_[first + kDegradedLosses - 1] < kDegradedWindow) degrade(slot);
  }
  if (n_lost_ == lost_.size() && lost_.front() - lost_.back() < kRestartWindow) {
    fail(RestartCause::tx_losses);
  }
  return true;
}

void RadioMonitor::lose_reception(int64_t slot) noexcept { degrade(slot); }

void RadioMonitor::degrade(int64_t slot) noexcept {
  last_loss_ = std::max(last_loss_, slot);
  if (status_.state == RadioState::running) status_.state = RadioState::degraded;
}

void RadioMonitor::fail(RestartCause cause) noexcept {
  if (status_.state != RadioState::restart) status_ = {RadioState::restart, cause};
}

RadioStatus RadioMonitor::update(int64_t now) noexcept {
  if (status_.state == RadioState::degraded && now - last_loss_ >= kRecovery) {
    status_.state = RadioState::running;
  }
  return status_;
}

}  // namespace gstack::gnb
