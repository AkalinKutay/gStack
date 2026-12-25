// One PUCCH from the grid to the UciEntry, one receive antenna. phy.md 5.4 allows 21 000 cycles on
// a P core, 10 us at 2.1 GHz, for UCI of up to 64 bits and E = 288.
//
//   phy_pucch_bench --benchmark_filter=receive
//   phy_pucch_bench --benchmark_filter=estimate    format 2 without its decisions and decoders

#include <benchmark/benchmark.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <random>
#include <span>
#include <string>
#include <vector>

#include "phy/uplink/pucch_channel.h"
#include "phy/uplink/pucch_kernels.h"
#include "phy/uplink/pucch_receiver.h"
#include "tests/phy/ldpc_encoder/cycle_counter.h"
#include "tests/phy/pucch/pucch_simulation.h"

namespace {

using gstack::cf32;
using namespace gstack::phy;

constexpr size_t kGrids = 32;  // different channels, bits and noise

// The largest cell. pdus: all of them send, or none.
std::vector<ResourceGrid> receive_grids(const std::vector<PucchPdu>& pdus, size_t n_rx,
                                        double snr_db, bool silent) {
  std::mt19937_64 random(1);
  std::vector<ResourceGrid> grids;
  for (size_t i = 0; i < kGrids; ++i) {
    ResourceGrid& grid = grids.emplace_back(n_rx, 106);
    for (size_t a = 0; a < n_rx; ++a) {
      for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
        for (cf32& value : grid.symbol(a, l)) {
          value = cf32(test::complex_normal(random, 1));
        }
      }
    }
    for (const PucchPdu& pdu : pdus) {
      const test::User user{.pdu = pdu, .snr_db = snr_db};
      const test::Uci uci = test::random_uci(user, random);
      for (size_t a = 0; a < n_rx && !silent; ++a) {
        test::add_received(test::transmit(pdu, 8, uci), test::kTdlC300, 100, user, 0, a, random,
                           grid);
      }
    }
  }
  return grids;
}

// Cycles for one PUCCH of the list, the share of start() included.
void receive(benchmark::State& state, const std::vector<PucchPdu>& pdus, size_t n_rx, double snr_db,
             bool silent) {
  const std::vector<ResourceGrid> grids = receive_grids(pdus, n_rx, snr_db, silent);
  const auto receiver = std::make_unique<PucchReceiver>();
  size_t next = 0;
  size_t present = 0;
  size_t all = 0;
  test::run_and_count(state, static_cast<double>(pdus.size()), [&] {
    receiver->start(grids[next++ % kGrids], 0, {0, 0, 8}, pdus);
    for (size_t i = 0; i < pdus.size(); ++i) {
      UciEntry entry = receiver->receive(i);
      const UciPart& part = pdus[i].harq_bits != 0 ? entry.harq : entry.sr;
      present += part.detection.state == DetState::Present ? 1 : 0;
      ++all;
      benchmark::DoNotOptimize(entry);
    }
  });
  state.counters["present"] = static_cast<double>(present) / static_cast<double>(all);
}

std::vector<PucchPdu> alone(PucchPdu pdu) { return {pdu}; }

// Three UEs in the same resource blocks, as for SRs and for the ACKs of Msg4 (ran-protocols.md
// 2.13).
std::vector<PucchPdu> three_sr() {
  std::vector<PucchPdu> pdus(3, test::format0_pdu(2, 0, 1));
  pdus[1].initial_cyclic_shift = 4;
  pdus[2].initial_cyclic_shift = 8;
  return pdus;
}

BENCHMARK_CAPTURE(receive, f0_2_symbols_2_bits_sr, alone(test::format0_pdu(2, 2, 1)), 1, 10, false);
BENCHMARK_CAPTURE(receive, f0_three_ues, three_sr(), 1, 10, false);
BENCHMARK_CAPTURE(receive, f1_14_symbols, alone(test::format1_pdu(2)), 1, 0, false);
BENCHMARK_CAPTURE(receive, f2_4_bits_1_rb, alone(test::format2_pdu(1, 2, 4)), 1, 10, false);
BENCHMARK_CAPTURE(receive, f2_9_bits_2_rb, alone(test::format2_pdu(2, 2, 4, 5)), 1, 10, false);
BENCHMARK_CAPTURE(receive, f2_9_bits_2_rb_silent, alone(test::format2_pdu(2, 2, 4, 5)), 1, 10,
                  true);
BENCHMARK_CAPTURE(receive, f2_11_bits_16_rb, alone(test::format2_pdu(16, 2, 11)), 1, 5, false);
BENCHMARK_CAPTURE(receive, f2_16_bits_2_rb, alone(test::format2_pdu(2, 2, 16)), 1, 10, false);
BENCHMARK_CAPTURE(receive, f2_22_bits_9_rb, alone(test::format2_pdu(9, 2, 22)), 1, 5, false);
BENCHMARK_CAPTURE(receive, f2_64_bits_9_rb, alone(test::format2_pdu(9, 2, 64)), 1, 10, false);
BENCHMARK_CAPTURE(receive, f2_64_bits_9_rb_2_rx, alone(test::format2_pdu(9, 2, 64)), 2, 10, false);
BENCHMARK_CAPTURE(receive, f2_22_bits_9_rb_low_snr, alone(test::format2_pdu(9, 2, 22)), 1, -6,
                  false);

void estimate(benchmark::State& state, uint16_t n_rb, size_t n_rx) {
  const PucchPdu pdu = test::format2_pdu(n_rb, 2, 4);
  const std::vector<ResourceGrid> grids = receive_grids({pdu}, n_rx, 10, false);
  const auto channel = std::make_unique<detail::PucchChannel>();
  const detail::PucchLayout layout{.slot = 8,
                                   .n_hops = 2,
                                   .n_symbols = 2,
                                   .first_rb = {pdu.start_prb, pdu.second_hop_prb},
                                   .first_crb = {pdu.start_prb, pdu.second_hop_prb}};
  std::vector<cf32> symbols(16 * size_t{n_rb});
  size_t next = 0;
  test::run_and_count(state, 1, [&] {
    const ResourceGrid& grid = grids[next++ % kGrids];
    detail::PucchChannel::Measured measured = channel->measure(grid, pdu, layout);
    benchmark::DoNotOptimize(channel->equalize(grid, pdu, layout, measured, symbols));
    benchmark::ClobberMemory();
  });
}
BENCHMARK_CAPTURE(estimate, f2_1_rb, 1, 1);
BENCHMARK_CAPTURE(estimate, f2_2_rb, 2, 1);
BENCHMARK_CAPTURE(estimate, f2_9_rb, 9, 1);
BENCHMARK_CAPTURE(estimate, f2_16_rb, 16, 1);
BENCHMARK_CAPTURE(estimate, f2_9_rb_2_rx, 9, 2);

void correlate(benchmark::State& state, const detail::PucchKernels* kernels) {
  gstack::AlignedVector<cf32> values(36, cf32{0.5F, -0.25F});
  test::run_and_count(state, 1, [&] {
    kernels->correlate(values.data(), values.data() + 12, values.data() + 24);
    benchmark::ClobberMemory();
  });
}
[[maybe_unused]] const bool registered = [] {
  for (const detail::PucchKernels* const kernels : detail::runnable_pucch_kernels()) {
    benchmark::RegisterBenchmark(("correlate/" + std::string(kernels->name)).c_str(), correlate,
                                 kernels);
  }
  return true;
}();

}  // namespace
