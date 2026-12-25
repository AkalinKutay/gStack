#include "ran/mac/sched/policy/priority_policy.h"

#include <algorithm>
#include <bit>
#include <cmath>

#include "phy/api/messages.h"
#include "ran/mac/sched/policy/traffic.h"
#include "ran/mac/tables/mcs.h"

namespace gstack::ran {
namespace {

struct Ranked {
  UeIndex ue;
  Demand demand;
  float metric;  // proportional fair
};

float rate_per_re(McsTable table, uint8_t mcs) noexcept {
  const ModCod modcod = mcs_modcod(table, mcs);
  return static_cast<float>(modcod.qam_order) * static_cast<float>(modcod.code_rate_x10240);
}

// PRBs that the UE can use of its share, one of n_sharing, with all its power by its last report
float usable_prbs(const UeSchedState& ue, float n_sharing) noexcept {
  // The CORESET has all whole groups of 6 PRBs of the carrier (2.4).
  const float share =
      static_cast<float>(6 * std::popcount(ue.config->pdcch.coreset_rb_bitmap)) / n_sharing;
  if (ue.phr_n_rb == 0) {
    return share;
  }
  constexpr float kLog2Of10 = 3.3219281F;
  const float n_rb =
      static_cast<float>(ue.phr_n_rb) * std::exp2(static_cast<float>(ue.phr_db) / 10 * kLog2Of10);
  return std::clamp(n_rb, 1.0F, share);
}

bool comes_before(const Ranked& a, const Ranked& b) noexcept {
  if (a.demand.first != b.demand.first) {
    return a.demand.first < b.demand.first;
  }
  if (a.demand.first != TrafficClass::Shared && a.demand.order != b.demand.order) {
    return a.demand.order < b.demand.order;
  }
  if (a.demand.shared_priority != b.demand.shared_priority) {
    return a.demand.shared_priority < b.demand.shared_priority;
  }
  return a.metric > b.metric;
}

template <class DemandOf, class RateOf, class AverageOf>
void rank_by(std::span<const UeSchedState> ues, SlotPoint slot, DemandOf demand_of, RateOf rate_of,
             AverageOf average_of, StaticVector<UeIndex, kMaxUe>& out) noexcept {
  StaticVector<Ranked, kMaxUe> ranked;
  for (const UeSchedState& ue : ues) {
    if (!ue.is_active(slot)) {
      continue;
    }
    const Demand demand = demand_of(ue);
    if (demand.bytes != 0) {
      constexpr float kLeastAverageBps = 1000;  // of a UE that got nothing for long
      ranked.push_back({.ue = ue.ue.index,
                        .demand = demand,
                        .metric = rate_of(ue) / std::max(average_of(ue), kLeastAverageBps)});
    }
  }
  std::sort(ranked.begin(), ranked.end(), comes_before);
  out.clear();
  for (const Ranked& entry : ranked) {
    out.push_back(entry.ue);
  }
}

}  // namespace

void PriorityPolicy::rank_dl(std::span<const UeSchedState> ues, SlotPoint slot,
                             StaticVector<UeIndex, kMaxUe>& out) noexcept {
  rank_by(
      ues, slot, dl_demand,
      [](const UeSchedState& ue) { return rate_per_re(ue.config->pdsch.mcs_table, ue.dl_mcs); },
      [](const UeSchedState& ue) { return ue.dl_avg_bps; }, out);
}

// The rate now is that of the PRBs the UE can use of its share (2.4). By the MCS alone, UEs with
// little power would fill the 8 places of a slot with a few PRBs each. By all PRBs that the power
// is enough for, they would starve beside UEs that get no more than a share either.
void PriorityPolicy::rank_ul(std::span<const UeSchedState> ues, SlotPoint slot,
                             StaticVector<UeIndex, kMaxUe>& out) noexcept {
  const auto n_with_data = std::count_if(ues.begin(), ues.end(), [](const UeSchedState& ue) {
    return std::any_of(ue.ul_bsr_bytes.begin(), ue.ul_bsr_bytes.end(),
                       [](uint32_t bytes) { return bytes != 0; });
  });
  const float n_sharing =
      std::clamp(static_cast<float>(n_with_data), 1.0F, static_cast<float>(phy::kMaxPusch));
  rank_by(
      ues, slot, ul_demand,
      [n_sharing](const UeSchedState& ue) {
        return rate_per_re(ue.config->pusch.mcs_table, ue.ul_mcs) * usable_prbs(ue, n_sharing);
      },
      [](const UeSchedState& ue) { return ue.ul_avg_bps; }, out);
}

}  // namespace gstack::ran
