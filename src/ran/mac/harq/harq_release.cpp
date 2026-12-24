#include "ran/mac/harq/harq_release.h"

#include <algorithm>

namespace gstack::ran {

void HarqReleaseQueue::add(Rnti rnti, uint16_t harq_mask) noexcept {
  for (phy::HarqRelease& entry : entries_) {
    if (entry.rnti == rnti) {
      entry.harq_mask |= harq_mask;
      return;
    }
  }
  entries_.push_back({.rnti = rnti, .harq_mask = harq_mask});
}

void HarqReleaseQueue::fill(phy::UlTtiRequest& request) noexcept {
  const auto move = [&](auto wanted) {
    size_t kept = 0;
    for (size_t i = 0; i < entries_.size(); ++i) {
      if (!wanted(entries_[i]) || !request.harq_release.try_push_back(entries_[i])) {
        entries_[kept++] = entries_[i];
      }
    }
    entries_.resize(kept);
  };
  move([&](const phy::HarqRelease& entry) {
    return std::any_of(request.pusch.begin(), request.pusch.end(),
                       [&](const phy::PuschPdu& pdu) { return pdu.rnti == entry.rnti; });
  });
  move([](const phy::HarqRelease&) { return true; });
}

bool HarqReleaseQueue::is_pending(Rnti rnti) const noexcept {
  return std::any_of(entries_.begin(), entries_.end(),
                     [rnti](const phy::HarqRelease& entry) { return entry.rnti == rnti; });
}

}  // namespace gstack::ran
