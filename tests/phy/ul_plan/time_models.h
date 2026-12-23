#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

#include "phy/ldpc/ul_plan.h"

// The two time estimates of the back ends, written for the test from the documents alone: earliest
// finishing worker (phy.md 5.4) and one GPU queue (orin-nx.md 4.7). Times in us inside.
namespace gstack::phy::test {

// Row sets of base graph 1 after 1, 2, 3 and 4 transmissions, and the second one of MCS 20
// (phy.md 4.1, orin-nx.md 6.2); edges as printed there.
struct RowSet {
  uint64_t rows;
  uint32_t edges;
};
constexpr uint64_t row_range(uint32_t first, uint32_t last) {
  return (uint64_t{2} << last) - (uint64_t{1} << first);
}
inline constexpr std::array<RowSet, 4> kTransmissions{{{0xF, 76},
                                                       {0xF | row_range(13, 35), 202},
                                                       {0xF | row_range(13, 45), 248},
                                                       {row_range(0, 45), 316}}};
inline constexpr RowSet kMcs20Second{row_range(0, 44), 312};

inline uint32_t edges_of(uint64_t rows) {
  for (const RowSet& set : kTransmissions) {
    if (set.rows == rows) {
      return set.edges;
    }
  }
  return kMcs20Second.edges;
}

using Window = std::pair<double, double>;  // begin, end; sorted, not overlapping

// End of work that starts at start and stands still in the busy windows.
inline double run(const std::vector<Window>& busy, double start, double work) {
  for (const auto& [begin, end] : busy) {
    if (end <= start) {
      continue;
    }
    if (start + work <= begin) {
      break;
    }
    work -= std::max(0.0, begin - start);
    start = end;
  }
  return start + work;
}

// --- CPU ----------------------------------------------------------------------------------------

// Thousand cycles of one code block, Z_c = 384, with 4 to 8 iterations (phy.md 5.3).
inline constexpr std::array<std::array<double, 5>, 4> kCyclesP{{{44, 55, 62, 69, 77},
                                                                {88, 107, 127, 149, 166},
                                                                {103, 127, 149, 172, 195},
                                                                {130, 158, 193, 217, 248}}};
inline constexpr std::array<std::array<double, 5>, 4> kCyclesE{{{82, 96, 108, 122, 135},
                                                                {162, 196, 230, 263, 296},
                                                                {193, 234, 273, 315, 355},
                                                                {234, 286, 337, 386, 438}}};

struct Worker {
  bool performance_core = false;
  double slowdown = 1;
  double free_at = 0;  // end of the work it already has
  std::vector<Window> busy;
};

class CpuModel {
 public:
  static constexpr double kWakeUs = 37;

  explicit CpuModel(std::vector<Worker> workers) : workers_(std::move(workers)) {}

  // End of the last code block of every slot.
  std::vector<double> ends(std::span<const UlPlanSlot> slots) const {
    std::vector<double> free_at;
    for (const Worker& worker : workers_) {
      free_at.push_back(worker.free_at);
    }
    std::vector<double> result;
    for (const UlPlanSlot& slot : slots) {
      double last = 0;
      for (size_t t = 0; t < slot.tbs.size(); ++t) {
        if ((slot.accepted >> t & 1) == 0) {
          continue;
        }
        for (uint32_t cb = 0; cb < slot.tbs[t].n_cb; ++cb) {
          const auto [worker, end] = earliest(slot.tbs[t], slot.limit, free_at);
          free_at[worker] = end;
          last = std::max(last, end);
        }
      }
      result.push_back(last);
    }
    return result;
  }

  bool operator()(std::span<const UlPlanSlot> slots) const noexcept {
    const std::vector<double> last = ends(slots);
    for (size_t s = 0; s < slots.size(); ++s) {
      if (last[s] * 1000 > static_cast<double>(slots[s].deadline_ns)) {
        return false;
      }
    }
    return true;
  }

 private:
  std::pair<size_t, double> earliest(const UlPlanTb& tb, uint8_t limit,
                                     const std::vector<double>& free_at) const {
    const double ready = static_cast<double>(tb.ready_ns) / 1000;
    std::pair<size_t, double> best{0, INFINITY};
    for (size_t i = 0; i < workers_.size(); ++i) {
      // l1-ul runs on the CPU of worker 0, which therefore is awake.
      const double start = free_at[i] > ready ? free_at[i] : ready + (i == 0 ? 0 : kWakeUs);
      const double end = run(workers_[i].busy, start, duration(workers_[i], tb, limit));
      if (end < best.second) {
        best = {i, end};
      }
    }
    return best;
  }

  static double duration(const Worker& worker, const UlPlanTb& tb, uint8_t limit) {
    size_t set = 0;
    while (kTransmissions[set].rows != tb.active_rows) {
      ++set;
    }
    const size_t n = limit - size_t{4};
    const double us = worker.performance_core ? kCyclesP[set][n] / 2.1 : kCyclesE[set][n] / 1.5;
    return us * worker.slowdown * tb.lifting_size / 384;
  }

  std::vector<Worker> workers_;
};

// --- GPU ----------------------------------------------------------------------------------------

class GpuModel {
 public:
  struct Graph {  // DL or front end graph; decoding is taken to stand still meanwhile
    double at, duration;
  };

  // t8: 8 iterations of a code block with all 46 rows, alone on its SM (orin-nx.md 6.2).
  // graphs: sorted by time; they run one after the other.
  GpuModel(double t8, double free_at, const std::vector<Graph>& graphs)
      : t8_(t8), free_at_(free_at) {
    double end = 0;
    for (const Graph& graph : graphs) {
      const double begin = std::max(end, graph.at);
      end = begin + graph.duration;
      busy_.push_back({begin, end});
    }
  }

  std::vector<double> ends(std::span<const UlPlanSlot> slots) const {
    std::vector<double> result;
    double end = free_at_;
    for (const UlPlanSlot& slot : slots) {
      double ready = 0;
      double work = 0;
      for (const double iteration : waves(slot)) {
        work += iteration * slot.limit + 10;
      }
      for (size_t t = 0; t < slot.tbs.size(); ++t) {
        ready = std::max(ready, static_cast<double>(slot.tbs[t].ready_ns) / 1000);
      }
      if (work == 0) {
        result.push_back(0);
        continue;
      }
      end = run(busy_, std::max(end, ready), work);
      result.push_back(end);
    }
    return result;
  }

  // An iteration that has begun always ends, so it is taken off the deadline.
  bool operator()(std::span<const UlPlanSlot> slots) const noexcept {
    const std::vector<double> last = ends(slots);
    for (size_t s = 0; s < slots.size(); ++s) {
      const std::vector<double> iterations = waves(slots[s]);
      if (iterations.empty()) {
        continue;
      }
      const double longest = *std::max_element(iterations.begin(), iterations.end());
      if ((last[s] + longest) * 1000 > static_cast<double>(slots[s].deadline_ns) ||
          code_blocks(slots[s]) > 32) {
        return false;
      }
    }
    return true;
  }

 private:
  static uint32_t code_blocks(const UlPlanSlot& slot) {
    uint32_t result = 0;
    for (size_t t = 0; t < slot.tbs.size(); ++t) {
      result += (slot.accepted >> t & 1) != 0 ? slot.tbs[t].n_cb : 0U;
    }
    return result;
  }

  // Time of one iteration for every wave: 8 SMs with one heavy or two light blocks (at most 27
  // rows) each. Light blocks also fill the free places of heavy waves (orin-nx.md 4.5, rule 5).
  std::vector<double> waves(const UlPlanSlot& slot) const {
    std::vector<uint32_t> heavy, light;
    for (size_t t = 0; t < slot.tbs.size(); ++t) {
      if ((slot.accepted >> t & 1) != 0) {
        const uint64_t rows = slot.tbs[t].active_rows;
        auto& kind = std::popcount(rows) <= 27 ? light : heavy;
        kind.insert(kind.end(), slot.tbs[t].n_cb, edges_of(rows));
      }
    }
    if (heavy.empty() && light.empty()) {
      return {};
    }
    constexpr std::array<std::pair<size_t, size_t>, 8> kKinds{
        {{0, 1}, {1, 0}, {0, 2}, {1, 1}, {2, 0}, {0, 3}, {1, 2}, {0, 4}}};
    const auto* kind = std::find_if(kKinds.begin(), kKinds.end(), [&](const auto& k) {
      return heavy.size() <= 8 * k.second &&
             heavy.size() + light.size() <= 16 * k.first + 8 * k.second;
    });
    if (kind == kKinds.end()) {
      return {t8_};  // more than 32 blocks: rejected by the caller
    }
    std::vector<uint32_t> order = heavy;
    order.insert(order.end(), light.begin(), light.end());
    std::vector<double> result;
    size_t next = 0;
    for (size_t wave = 0; wave < kind->first + kind->second && next < order.size(); ++wave) {
      const bool is_heavy = wave < kind->second;
      const size_t end = std::min(order.size(), next + (is_heavy ? 8 : 16));
      const uint32_t edges = *std::max_element(order.begin() + static_cast<ptrdiff_t>(next),
                                               order.begin() + static_cast<ptrdiff_t>(end));
      result.push_back(t8_ / 8 * edges / 316 * (is_heavy ? 1 : 2));
      next = end;
    }
    return result;
  }

  double t8_, free_at_;
  std::vector<Window> busy_;
};

}  // namespace gstack::phy::test
