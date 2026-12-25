// The only file of the tests that knows a back end: decoder.h has no function that makes one.

#include "tests/phy/backend/ldpc_cpu_backend.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "common/exec/worker_pool.h"
#include "common/rt/thread.h"
#include "common/time/slot_clock.h"
#include "phy/ldpc/cpu/cpu_decoder.h"
#include "phy/ldpc/cpu/kernels.h"
#include "phy/ldpc/tables/base_graph.h"

namespace gstack::phy::backend {
namespace {

// About the shape of docs/phy.md 5.3, in proportion to Z_c. Measuring the costs takes a third of a
// second each time, and the checks do not depend on them.
LdpcCostModel make_costs(float cycles_per_edge) {
  LdpcCostModel model{};
  for (auto& graph : model.cost) {
    for (size_t i = 0; i < graph.size(); ++i) {
      const float edge = cycles_per_edge * static_cast<float>(kLiftingSizes.z[i]) / 384;
      const LdpcCostModel::Fit four{.core = 90 * edge, .per_row = 2 * edge, .per_edge = edge};
      graph.at(i) = {
          .it4 = four,
          .it8 = {
              .core = 2 * four.core, .per_row = 2 * four.per_row, .per_edge = 2 * four.per_edge}};
    }
  }
  return model;
}

class CpuSetup final : public LdpcSetup {
 public:
  explicit CpuSetup(size_t workers)
      : clock_(workers == 0 ? SlotClock::Mode::stepped : SlotClock::Mode::realtime, 23'040'000,
               11'520, 0) {
    clock_.observe(23'040'000);
    std::vector<rt::ThreadSpec> threads(workers);
    for (size_t i = 0; i < workers; ++i) {
      // CPUs that no machine of ours has: the threads are not pinned.
      specs_.push_back({.cpu = static_cast<uint8_t>(240 + i),
                        .core = i % 2 == 0 ? CoreClass::P : CoreClass::E,
                        .khz = 2'000'000});
      threads[i].name = "test-ldpc/" + std::to_string(i);
    }
    Result<std::unique_ptr<WorkerPool>> pool = WorkerPool::create(specs_, threads, clock_);
    if (!pool) {
      throw std::runtime_error(pool.error().message);
    }
    pool_ = std::move(pool).value();
    decoder_ = std::make_unique<CpuLdpcDecoder>(
        *pool_, specs_, clock_, LdpcCosts{.p = make_costs(60), .e = make_costs(100)});
  }

  LdpcDecoder& decoder() override { return *decoder_; }
  uint64_t now_ns() const override { return static_cast<uint64_t>(clock_.now_ns()); }

 private:
  SlotClock clock_;
  std::vector<WorkerSpec> specs_;
  std::unique_ptr<WorkerPool> pool_;
  std::unique_ptr<CpuLdpcDecoder> decoder_;
};

}  // namespace

LdpcFactory cpu_ldpc_factory() {
  return {.name = "cpu", .make = [](size_t workers) -> std::unique_ptr<LdpcSetup> {
            return std::make_unique<CpuSetup>(workers);
          }};
}

std::string_view cpu_ldpc_kernels() { return detail::ldpc_kernels().name; }

}  // namespace gstack::phy::backend
