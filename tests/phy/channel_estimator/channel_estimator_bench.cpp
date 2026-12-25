#include <benchmark/benchmark.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <random>
#include <span>
#include <vector>

#include "common/types.h"
#include "phy/common/llr.h"
#include "phy/common/resource_grid.h"
#include "phy/modulation/demapper.h"
#include "phy/uplink/channel_estimator.h"
#include "phy/uplink/equalizer.h"
#include "tests/bench/iterations.h"
#include "tests/phy/channel_estimator/uplink_channel.h"

namespace {

using namespace gstack;

constexpr size_t kMaxRb = 106;

// Core cycles, whatever the frequency was: a chain of dependent single-cycle instructions, timed
// right behind the benchmark, gives the length of one cycle (phy.md 5.3).
class CycleCounter {
 public:
  void start() { begin_ = Clock::now(); }
  double cycles() const {
    const double elapsed = seconds(Clock::now() - begin_);
    double chain = 1;
    for (int attempt = 0; attempt < 5; ++attempt) {
      uint64_t x = 0x123456789ABCDEF;
      const auto begin = Clock::now();
      benchmark::DoNotOptimize(x);
      for (int i = 0; i < 20000; ++i) {
        x ^= x >> 1;
      }
      benchmark::DoNotOptimize(x);
      chain = std::min(chain, seconds(Clock::now() - begin));
    }
    return elapsed / (chain / 40000);
  }

 private:
  using Clock = std::chrono::steady_clock;
  static double seconds(Clock::duration d) { return std::chrono::duration<double>(d).count(); }
  Clock::time_point begin_;
};

struct Scene {
  phy::UplinkSignal signal{};
  phy::ResourceGrid received;

  Scene(const phy::UplinkSignal& s, size_t n_antennas) : signal(s), received(n_antennas, kMaxRb) {
    std::mt19937_64 random(1);
    phy::ResourceGrid sent(1, kMaxRb);
    phy::test::send_qpsk(signal, random, sent);
    std::vector<phy::test::Response> responses;
    for (size_t a = 0; a < n_antennas; ++a) {
      responses.emplace_back(
          phy::test::ChannelSpec{.paths = phy::test::kTdlC300, .doppler_hz = 100},
          sent.n_subcarriers(), random);
    }
    phy::test::receive(sent, responses, 1e-3, random, received);
  }
};

phy::UplinkSignal pusch(uint16_t n_rb, uint16_t dmrs_symbol_mask) {
  phy::UplinkSignal signal{};
  signal.n_cdm_groups_no_data = 2;
  signal.slot = 8;
  signal.dmrs_scrambling_id = 1;
  signal.blocks.push_back({0, n_rb});
  signal.hops.push_back({0, 14, dmrs_symbol_mask, 0});
  return signal;
}

constexpr uint16_t kPos1 = 1 << 2 | 1 << 11;
constexpr uint16_t kPos2 = 1 << 2 | 1 << 7 | 1 << 11;

void estimate(benchmark::State& state, const phy::UplinkSignal& signal, size_t n_antennas) {
  const Scene scene(signal, n_antennas);
  static phy::ChannelEstimator estimator(kMaxRb);
  phy::ChannelEstimate out(n_antennas, kMaxRb);
  CycleCounter counter;
  counter.start();
  for (auto _ : state) {
    estimator.estimate(scene.received, scene.signal, out);
    benchmark::ClobberMemory();
  }
  state.counters["cycles"] = counter.cycles() / static_cast<double>(bench::iterations(state));
}

// Steps 1 to 8 of phy.md 3.3: what the budget of phy.md 5.4 holds. qam_order 0: without demap().
void receive(benchmark::State& state, const phy::UplinkSignal& signal, size_t n_antennas,
             uint8_t qam_order) {
  const Scene scene(signal, n_antennas);
  static phy::ChannelEstimator estimator(kMaxRb);
  phy::ChannelEstimate out(n_antennas, kMaxRb);
  AlignedVector<cf32> symbols(kMaxRb * phy::kSubcarriersPerRb);
  AlignedVector<float> noise_var(symbols.size());
  AlignedVector<int8_t> llr(phy::kSymbolsPerSlot * symbols.size() * 8);
  size_t n_re = 0;
  CycleCounter counter;
  counter.start();
  for (auto _ : state) {
    estimator.estimate(scene.received, scene.signal, out);
    n_re = 0;
    for (size_t l = 0; l < phy::kSymbolsPerSlot; ++l) {
      const size_t n = phy::equalize(scene.received, out, l, symbols, noise_var);
      if (qam_order != 0) {
        phy::demap(qam_order, std::span(symbols).first(n), std::span(noise_var).first(n),
                   phy::kLlrScale, std::span(llr).subspan(n_re * qam_order, n * qam_order));
      }
      n_re += n;
    }
    benchmark::ClobberMemory();
  }
  const double cycles = counter.cycles() / static_cast<double>(bench::iterations(state));
  state.counters["cycles"] = cycles;
  state.counters["cycles/RE"] = cycles / static_cast<double>(n_re);
}

BENCHMARK_CAPTURE(estimate, pusch_106rb, pusch(106, kPos1), 1);
BENCHMARK_CAPTURE(estimate, pusch_51rb, pusch(51, kPos1), 1);
BENCHMARK_CAPTURE(estimate, pusch_1rb, pusch(1, kPos1), 1);
BENCHMARK_CAPTURE(receive, pusch_106rb_without_demap, pusch(106, kPos1), 1, 0);
BENCHMARK_CAPTURE(receive, pusch_106rb_256qam, pusch(106, kPos1), 1, 8);
BENCHMARK_CAPTURE(receive, pusch_106rb_256qam_3dmrs, pusch(106, kPos2), 1, 8);
BENCHMARK_CAPTURE(receive, pusch_106rb_256qam_2rx, pusch(106, kPos1), 2, 8);
BENCHMARK_CAPTURE(receive, pusch_51rb_without_demap, pusch(51, kPos1), 1, 0);
BENCHMARK_CAPTURE(receive, pusch_51rb_256qam, pusch(51, kPos1), 1, 8);
BENCHMARK_CAPTURE(receive, pusch_2rb_qpsk_3dmrs, pusch(2, kPos2), 1, 2);

}  // namespace
