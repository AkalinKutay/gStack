// Cycles of one code block without early termination (phy.md 5.3, 5.4): the CRC is computed after
// every iteration but never holds. And those of one check of the joint plan. Pin it to a P or an E
// core.

#include <benchmark/benchmark.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "phy/ldpc/cpu/block_decoder.h"
#include "phy/ldpc/row_set.h"
#include "tests/phy/ldpc_decoder/decoder_test_util.h"
#include "tests/phy/ldpc_encoder/cycle_counter.h"

namespace gstack::phy {
namespace {

// Arguments: base graph, Z_c, transmissions that filled the buffer (rv 0, 2, 3, 1), iterations.
void ldpc_decode(benchmark::State& state) {
  const auto base_graph = static_cast<uint8_t>(state.range(0));
  const auto z = static_cast<uint16_t>(state.range(1));
  const LdpcSegmentation code = test::code_of(base_graph, z, 0, CbCrc::Crc24B);
  constexpr std::array<uint8_t, 4> kRvs = {0, 2, 3, 1};
  uint64_t rows = 0;
  for (size_t t = 0; t < static_cast<size_t>(state.range(2)); ++t) {
    // The code rate of MCS 27, 0.93.
    const uint32_t e = code.info_bits / 25U * 27U / 8 * 8;
    rows |= transmitted_rows(rate_matching(code, kRvs.at(t), 8), e);
  }
  // As many blocks as a TB of 40 MHz has: the LLRs do not come out of the L1 cache.
  std::mt19937_64 random(1);
  std::vector<AlignedVector<int8_t>> llr(14, AlignedVector<int8_t>(code.n_cb));
  for (AlignedVector<int8_t>& block : llr) {
    std::generate(block.begin(), block.end(),
                  [&] { return static_cast<int8_t>(static_cast<int>(random() % 64) - 32); });
  }
  const auto decoder = std::make_unique<detail::BlockDecoder>();
  LdpcJob job{};
  test::describe(code, rows, job);
  size_t next = 0;
  test::run_and_count(state, static_cast<double>(count_rows(base_graph, rows).edges), [&] {
    decoder->start(job, llr[next++ % llr.size()].data());
    for (int64_t i = 0; i < state.range(3); ++i) {
      decoder->iterate();
      benchmark::DoNotOptimize(decoder->crc_holds());
    }
  });
}
BENCHMARK(ldpc_decode)
    ->ArgNames({"bg", "z", "tx", "it"})
    ->ArgsProduct({{1}, {384}, {1, 2, 3, 4}, {4, 8}})
    ->ArgsProduct({{1}, {208, 96}, {1, 4}, {8}})
    ->ArgsProduct({{2}, {384, 104}, {1, 4}, {8}});

// fits() for two UL slots. Arguments: TBs per slot, code blocks per TB.
void ldpc_plan_fits(benchmark::State& state) {
  const SlotClock clock(SlotClock::Mode::realtime, 23'040'000, 11'520, 0);
  std::vector<WorkerSpec> specs;
  std::vector<rt::ThreadSpec> threads(5);
  for (size_t i = 0; i < threads.size(); ++i) {
    threads[i].name = "bench-ldpc/" + std::to_string(i);
    specs.push_back({static_cast<uint8_t>(240 + i), i == 0 ? CoreClass::P : CoreClass::E,
                     i == 0 ? 2'100'000U : 1'500'000U});
  }
  const auto pool = std::move(WorkerPool::create(specs, threads, clock).value());
  LdpcCostModel model{};
  model.cost[0].fill({.it4 = {44e3F, -100, 400}, .it8 = {77e3F, -200, 900}});
  const CpuLdpcDecoder decoder(*pool, specs, clock, {.p = model, .e = model});
  std::array<UlPlanSlot, 2> slots{};
  for (UlPlanSlot& slot : slots) {
    for (int64_t i = 0; i < state.range(0); ++i) {
      slot.tbs.push_back({.ready_ns = UINT64_MAX / 4,
                          .active_rows = (uint64_t{1} << 46) - 1,
                          .lifting_size = 384,
                          .base_graph = 1,
                          .n_cb = static_cast<uint8_t>(state.range(1))});
    }
    slot.accepted = static_cast<uint8_t>((1U << slot.tbs.size()) - 1);
    slot.limit = 8;
    slot.deadline_ns = UINT64_MAX / 2;
  }
  test::run_and_count(state, 1, [&] { benchmark::DoNotOptimize(decoder.fits(slots, false)); });
}
BENCHMARK(ldpc_plan_fits)->ArgNames({"tb", "cb"})->Args({1, 14})->Args({8, 2})->Args({8, 16});

}  // namespace
}  // namespace gstack::phy
