#include "ran/mac/sched/policy/traffic.h"

#include <algorithm>

namespace gstack::ran {
namespace {

constexpr uint8_t kImsSignalling = 5;  // 5QI

// MAC and RLC headers: 6 bytes for every SDU of a TB, which seldom are shorter than 100 bytes, and
// for one more segment at either end.
constexpr uint32_t with_headers(uint32_t bytes) noexcept { return bytes + bytes / 16 + 12; }

struct Limits {  // bytes that the UE may still send
  int64_t ambr, integrity;
};

struct Queue {
  const LogicalChannelConfig* config;
  uint32_t bytes, wait_us;
  int64_t gfbr_tokens, mfbr_tokens;
};

int64_t take(int64_t bytes, int64_t limit) noexcept { return std::clamp<int64_t>(limit, 0, bytes); }

// The tokens of a rate limit, but none before they are enough for all that waits or for 10 ms
// (2.4.1). A UE at its limit has a low average rate, so it comes first. With the few bytes of each
// slot it would take a DCI in every one, and some such UEs all CCEs. on_the_air: grants, whose
// tokens are taken when their data are there. A bucket for less than two portions, from an
// averaging window below 20 ms, would run over while it fills, and the flow would miss its rate.
int64_t in_portions(int64_t tokens, uint64_t bps, uint64_t depth, uint64_t waiting,
                    uint32_t on_the_air) noexcept {
  constexpr uint64_t kPortionsPerSecond = 100;
  const uint64_t portion = bps / 8 / kPortionsPerSecond;
  const bool is_enough = depth < 2 * portion || tokens >= static_cast<int64_t>(waiting) ||
                         tokens - int64_t{on_the_air} >= static_cast<int64_t>(portion);
  return is_enough ? tokens : 0;
}

uint64_t depth_bytes(uint64_t bps, uint32_t window_ms) noexcept {
  return bps / 8 * window_ms / 1000;
}
uint32_t window_of(const FlowQos& qos) noexcept {
  return qos.averaging_ms == 0 ? kRateWindowMs : qos.averaging_ms;
}

void note(Demand& demand, TrafficClass traffic_class, int64_t order) noexcept {
  if (traffic_class < demand.first || (traffic_class == demand.first && order < demand.order)) {
    demand.first = traffic_class;
    demand.order = order;
  }
}

class Collector {
 public:
  explicit Collector(const Limits& limits) noexcept : limits_(limits) {}

  void add(const Queue& queue) noexcept {
    const LogicalChannelConfig& config = *queue.config;
    if (queue.bytes == 0) {
      return;
    }
    if (config.drb == 0) {
      note(demand_, TrafficClass::Signalling, config.lcid);
      add_bytes(queue.bytes, queue.bytes);
      return;
    }
    const FlowQos& qos = config.qos;
    int64_t bytes = queue.bytes;
    bytes = take(bytes, qos.gbr ? queue.mfbr_tokens : limits_.ambr);
    if (config.integrity) {
      bytes = take(bytes, limits_.integrity);
      limits_.integrity -= bytes;
    }
    if (bytes == 0) {
      return;
    }
    if (!qos.gbr) {
      limits_.ambr -= bytes;
    }
    const bool may_wait = !qos.gbr && qos.five_qi != kImsSignalling;
    const int64_t budget_us = int64_t{1000} * qos.an_pdb_ms;
    int64_t urgent = 0;
    if (!may_wait && 2 * int64_t{queue.wait_us} > budget_us) {
      note(demand_, TrafficClass::Late, budget_us - queue.wait_us);
      urgent = bytes;
    } else if (!may_wait && (!qos.gbr || queue.gfbr_tokens > 0)) {
      note(demand_, TrafficClass::Guaranteed, qos.priority_level);
      urgent = qos.gbr ? take(bytes, queue.gfbr_tokens) : bytes;
    }
    if (urgent < bytes) {
      note(demand_, TrafficClass::Shared, qos.priority_level);
      demand_.shared_priority = std::min(demand_.shared_priority, qos.priority_level);
    }
    add_bytes(urgent, bytes);
  }

  Demand demand() const noexcept { return demand_; }

 private:
  void add_bytes(int64_t urgent, int64_t bytes) noexcept {
    const auto headed = [](int64_t n) {
      // Far more than a TB; the sum of all channels stays in range.
      constexpr int64_t kEnough = int64_t{1} << 20;
      return n == 0 ? 0U : with_headers(static_cast<uint32_t>(std::min(n, kEnough)));
    };
    demand_.urgent_bytes += headed(urgent);
    demand_.bytes += headed(bytes);
  }

  Limits limits_;
  Demand demand_;
};

}  // namespace

Demand dl_demand(const UeSchedState& ue) noexcept {
  uint64_t waiting = 0;  // of what the AMBR limits
  for (const LcSchedState& channel : ue.channels) {
    if (channel.dl_open && channel.config->drb != 0 && !channel.config->qos.gbr) {
      waiting += channel.pending_bytes;
    }
  }
  Collector collector(
      {.ambr = in_portions(ue.ambr_dl_tokens, ue.config->sched.ambr_dl,
                           depth_bytes(ue.config->sched.ambr_dl, kRateWindowMs), waiting, 0),
       .integrity = INT64_MAX});
  for (const LcSchedState& channel : ue.channels) {
    if (channel.dl_open) {
      collector.add({.config = channel.config,
                     .bytes = channel.pending_bytes,
                     .wait_us = channel.head_wait_us,
                     .gfbr_tokens = channel.gfbr_dl_tokens,
                     .mfbr_tokens = in_portions(
                         channel.mfbr_dl_tokens, channel.config->qos.mfbr_dl,
                         depth_bytes(channel.config->qos.mfbr_dl, window_of(channel.config->qos)),
                         channel.pending_bytes, 0)});
    }
  }
  return collector.demand();
}

Demand ul_demand(const UeSchedState& ue) noexcept {
  uint64_t waiting = 0;
  for (const uint32_t bytes : ue.ul_bsr_bytes) {
    waiting += bytes;
  }
  const UeSchedConfig& limits = ue.config->sched;
  const uint64_t integrity_bps = uint64_t{1000} * limits.integrity_max_kbps_ul;
  Collector collector({.ambr = in_portions(ue.ambr_ul_tokens, limits.ambr_ul,
                                           depth_bytes(limits.ambr_ul, kRateWindowMs), waiting,
                                           ue.ul_granted_bytes),
                       .integrity = limits.integrity_max_kbps_ul != 0
                                        ? in_portions(ue.integrity_ul_tokens, integrity_bps,
                                                      depth_bytes(integrity_bps, kRateWindowMs),
                                                      waiting, ue.ul_granted_bytes)
                                        : INT64_MAX});
  for (size_t lcg = 0; lcg < kMaxLcg; ++lcg) {
    if (ue.ul_bsr_bytes[lcg] == 0) {
      continue;
    }
    // The report does not tell the channels of a group apart: that with the best priority counts,
    // and the tokens of all.
    Queue queue{.config = nullptr,
                .bytes = ue.ul_bsr_bytes[lcg],
                .wait_us = ue.ul_wait_us[lcg],
                .gfbr_tokens = 0,
                .mfbr_tokens = 0};
    uint64_t mfbr = 0;
    uint64_t depth = 0;
    for (const LcSchedState& channel : ue.channels) {
      if (channel.config->lcg != lcg) {
        continue;
      }
      queue.gfbr_tokens += std::max<int64_t>(0, channel.gfbr_ul_tokens);
      queue.mfbr_tokens += std::max<int64_t>(0, channel.mfbr_ul_tokens);
      mfbr += channel.config->qos.mfbr_ul;
      depth += depth_bytes(channel.config->qos.mfbr_ul, window_of(channel.config->qos));
      if (queue.config == nullptr || channel.config->priority < queue.config->priority) {
        queue.config = channel.config;
      }
    }
    if (queue.config != nullptr) {
      queue.mfbr_tokens =
          in_portions(queue.mfbr_tokens, mfbr, depth, queue.bytes, ue.ul_granted_bytes);
      collector.add(queue);
    }
  }
  Demand demand = collector.demand();
  // The UE fills what it has been granted with the most urgent data.
  demand.urgent_bytes -= std::min(demand.urgent_bytes, ue.ul_granted_bytes);
  demand.bytes -= std::min(demand.bytes, ue.ul_granted_bytes);
  if (demand.bytes == 0) {
    demand = {};
  } else if (demand.urgent_bytes == 0) {
    demand.first = TrafficClass::Shared;
  }
  // A UE with a report asks again for data of a higher priority than all that it has reported, or
  // because its data has waited for the whole retxBSR-Timer (TS 38.321 V17.15.0 5.4.5).
  if (ue.sr_pending) {
    if (demand.first != TrafficClass::Signalling) {
      demand.first = TrafficClass::Signalling;
      demand.order = kInf16;  // after the SRBs
      demand.shared_priority = 0xFF;
    }
    demand.urgent_bytes = std::max(demand.urgent_bytes, kFirstGrantBytes);
    demand.bytes = std::max(demand.bytes, demand.urgent_bytes);
  }
  return demand;
}

}  // namespace gstack::ran
