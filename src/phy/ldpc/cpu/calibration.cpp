#include "phy/ldpc/cpu/calibration.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <random>
#include <thread>
#include <vector>

#include "common/arch/arch.h"
#include "common/types.h"
#include "phy/ldpc/cpu/block_decoder.h"

namespace gstack::phy::detail {
namespace {

constexpr size_t kWarmUps = 2, kRepetitions = 16;
constexpr std::array<uint8_t, 2> kIterations = {4, 8};

using Points = std::array<std::array<CostPoints, kLiftingSizeCount>, 2>;  // [base_graph - 1][z]

struct alignas(kCacheLine) Lane {  // one worker
  BlockDecoder decoder;
  LdpcJob job{};
  Points points{};
};

class Measurement {
 public:
  explicit Measurement(std::span<const WorkerSpec> workers) : workers_(workers) {
    for (size_t i = 0; i < workers.size(); ++i) {
      lanes_.push_back(std::make_unique<Lane>());
    }
    // Any values do: without a valid code word the decoder has the same work in every iteration.
    std::minstd_rand random(1);
    std::generate(llr_.begin(), llr_.end(),
                  [&] { return static_cast<int8_t>(static_cast<int>(random() % 64) - 32); });
  }

  // Once on every worker: nobody leaves before all have come.
  void run(size_t worker) noexcept {
    Lane& lane = *lanes_[worker];
    size_t meetings = 0;
    for (uint8_t base_graph = 1; base_graph <= 2; ++base_graph) {
      const std::array<uint64_t, kCostRowSets> sets = cost_row_sets(base_graph);
      for (size_t z = 0; z < kLiftingSizeCount; ++z) {
        prepare(lane.job, base_graph, kLiftingSizes.z[z]);
        for (size_t t = 0; t < kIterations.size(); ++t) {
          for (size_t set = 0; set < kCostRowSets; ++set) {
            lane.job.active_rows = sets[set];
            meet(++meetings);
            lane.points[base_graph - 1U][z][t][set] =
                measure(lane, kIterations[t], workers_[worker].khz);
          }
        }
      }
    }
    finished_.fetch_add(1, std::memory_order_release);
  }

  [[nodiscard]] bool finished() const noexcept {
    return finished_.load(std::memory_order_acquire) == workers_.size();
  }

  [[nodiscard]] LdpcCostModel model(CoreClass core) const noexcept {
    LdpcCostModel model{};
    std::array<CostPoints, WorkerPool::kMaxWorkers> measured{};
    for (size_t g = 0; g < 2; ++g) {
      for (size_t z = 0; z < kLiftingSizeCount; ++z) {
        size_t count = 0;
        for (size_t i = 0; i < workers_.size(); ++i) {
          if (workers_[i].core == core) {
            measured.at(count++) = lanes_[i]->points[g][z];
          }
        }
        model.cost[g][z] =
            slowest_cost(static_cast<uint8_t>(g + 1), std::span(measured).first(count));
      }
    }
    return model;
  }

 private:
  void meet(size_t meeting) noexcept {
    arrived_.fetch_add(1, std::memory_order_acq_rel);
    while (arrived_.load(std::memory_order_acquire) < meeting * workers_.size()) {
      arch::cpu_relax();
    }
  }

  static void prepare(LdpcJob& job, uint8_t base_graph, uint16_t lifting_size) noexcept {
    const BaseGraph& graph = kBaseGraphs[base_graph - 1];
    job.base_graph = base_graph;
    job.lifting_size = lifting_size;
    job.n_cb = static_cast<uint16_t>((graph.columns - 2U) * lifting_size);
    // Whole bytes, as in every real block.
    job.info_bits = static_cast<uint16_t>(graph.info_columns * lifting_size / 8 * 8);
    job.filler_bits = static_cast<uint16_t>(graph.info_columns * lifting_size - job.info_bits);
    job.out_bits = job.info_bits;
    job.crc = CbCrc::Crc24B;
  }

  // Median cycles of a block without early termination.
  float measure(Lane& lane, uint8_t iterations, uint32_t khz) noexcept {
    std::array<int64_t, kRepetitions> times{};
    for (size_t i = 0; i < kWarmUps + kRepetitions; ++i) {
      const uint64_t begin = arch::ticks();
      lane.decoder.start(lane.job, llr_.data());
      bool valid = false;
      for (uint8_t n = 0; n < iterations; ++n) {
        lane.decoder.iterate();
        valid |= lane.decoder.crc_holds();
      }
      const int64_t time = arch::ticks_to_ns(arch::ticks() - begin);
      // Uses the result of the CRC, so that nothing of it can be left out.
      times[i % kRepetitions] = time + (valid ? 1 : 0);
    }
    std::nth_element(times.begin(), times.begin() + kRepetitions / 2, times.end());
    return static_cast<float>(times[kRepetitions / 2]) * static_cast<float>(khz) * 1e-6F;
  }

  std::span<const WorkerSpec> workers_;
  std::vector<std::unique_ptr<Lane>> lanes_;
  alignas(kCacheLine) std::array<int8_t, size_t{66} * kMaxLiftingSize> llr_{};
  alignas(kCacheLine) std::atomic<size_t> arrived_{0};
  std::atomic<size_t> finished_{0};
};

}  // namespace

LdpcCosts measure_costs(WorkerPool& pool, std::span<const WorkerSpec> workers) {
  if (workers.empty()) {
    return {};
  }
  const auto measurement = std::make_unique<Measurement>(workers);
  Measurement* const shared = measurement.get();
  std::array<PoolTask, WorkerPool::kMaxWorkers> tasks{};
  std::fill_n(tasks.begin(), workers.size(),
              PoolTask{.fn = [shared](uint32_t worker) noexcept { shared->run(worker); }});
  GSTACK_ASSERT(pool.submit(std::span(tasks).first(workers.size())) &&
                "the pool has nothing else to do");
  while (!shared->finished()) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return {.p = shared->model(CoreClass::P), .e = shared->model(CoreClass::E)};
}

LdpcCostModel::Cost slowest_cost(uint8_t base_graph, std::span<const CostPoints> workers) noexcept {
  CostPoints largest{};
  for (const CostPoints& measured : workers) {
    for (size_t t = 0; t < largest.size(); ++t) {
      for (size_t set = 0; set < kCostRowSets; ++set) {
        largest[t][set] = std::max(largest[t][set], measured[t][set]);
      }
    }
  }
  // 4 more iterations take much more than half of what loading and 4 iterations do. On a machine
  // that does not leave the workers alone the medians may say otherwise.
  for (size_t set = 0; set < kCostRowSets; ++set) {
    largest[1][set] = std::max(largest[1][set], 1.5F * largest[0][set]);
  }
  return fit_cost(base_graph, largest[0], largest[1]);
}

double slowest_corner(const LdpcCostModel& model, CoreClass core) noexcept {
  // phy.md 5.3, base graph 1, Z_c = 384; thousand cycles of the row sets after 4 and 8 iterations.
  constexpr std::array<std::array<double, kCostRowSets>, 2> kP = {{{44, 83, 130}, {77, 156, 250}}};
  constexpr std::array<std::array<double, kCostRowSets>, 2> kE = {
      {{71, 136, 225}, {122, 252, 434}}};
  const auto& expected = core == CoreClass::P ? kP : kE;
  const std::array<uint64_t, kCostRowSets> sets = cost_row_sets(1);
  double worst = 0;
  for (size_t t = 0; t < kIterations.size(); ++t) {
    for (size_t set = 0; set < kCostRowSets; ++set) {
      const double cycles =
          model.cycles(1, lifting_index(kMaxLiftingSize), sets[set], kIterations[t]);
      worst = std::max(worst, cycles / (1000 * expected[t][set]));
    }
  }
  return worst;
}

}  // namespace gstack::phy::detail
