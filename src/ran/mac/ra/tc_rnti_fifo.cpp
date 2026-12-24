#include "ran/mac/ra/tc_rnti_fifo.h"

#include <numeric>

namespace gstack::ran {

TcRntiFifo::TcRntiFifo() noexcept : n_queued_(kSize) {
  std::iota(queue_.begin(), queue_.end(), kFirstTcRnti);
  queued_.set();
}

std::optional<Rnti> TcRntiFifo::take(const HarqReleaseQueue& releases) noexcept {
  // Skips the claimed ones, at most one for each UE.
  while (n_queued_ != 0) {
    const Rnti rnti = queue_[first_];
    const size_t index = rnti - kFirstTcRnti;
    const bool claimed = used_[index];
    if (!claimed && releases.is_pending(rnti)) {
      return std::nullopt;
    }
    first_ = (first_ + 1) % kSize;
    --n_queued_;
    queued_.reset(index);
    if (!claimed) {
      used_.set(index);
      return rnti;
    }
  }
  return std::nullopt;
}

void TcRntiFifo::claim(Rnti rnti) noexcept {
  if (is_mine(rnti)) {
    used_.set(rnti - kFirstTcRnti);
  }
}

void TcRntiFifo::put(Rnti rnti) noexcept {
  if (!is_mine(rnti)) {
    return;
  }
  const size_t index = rnti - kFirstTcRnti;
  GSTACK_ASSERT(used_[index] && "RNTI put back twice");
  used_.reset(index);
  if (!queued_[index]) {
    queue_[(first_ + n_queued_++) % kSize] = rnti;
    queued_.set(index);
  }
}

}  // namespace gstack::ran
