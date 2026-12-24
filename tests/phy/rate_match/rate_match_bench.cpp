// One slot of 40 MHz with all PRBs and one TB. Items are coded bits or LLRs.

#include <benchmark/benchmark.h>

#include <algorithm>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "phy/common/limits.h"
#include "phy/crc/crc.h"
#include "phy/ldpc/encoder.h"
#include "phy/ldpc/rate_match.h"
#include "phy/ldpc/rate_match_kernels.h"
#include "tests/phy/ldpc_encoder/cycle_counter.h"

namespace gstack::phy {
namespace {

using detail::RateMatchKernels;
using test::run_and_count;

// The TB of a modulation order at MCS 4, 9, 17 and 27 of TS 38.214 V17.16.0 Table 5.1.3.1-2, that
// is R = 0.59, 0.60, 0.75 and 0.93, and its size after 5.1.3.2: 13992 REs in DL, 15264 in UL
// (phy.md 5.2).
struct Tb {
  uint32_t dl_bits, ul_bits;
};
constexpr Tb kTbs[4] = {{16392, 17928}, {33816, 36896}, {63528, 69672}, {104496, 112648}};
constexpr uint32_t kDlRe = 111936 / 8;
constexpr uint32_t kUlRe = 122112 / 8;
constexpr uint32_t kDlLbrm = 122976;  // TBS_LBRM of 106 PRBs, one layer, 256QAM (phy.md 4.1)

const Tb& tb_of(uint32_t qm) { return kTbs[qm / 2 - 1]; }

LdpcSegmentation segmentation(uint32_t tb_bits, uint32_t tbs_lbrm) {
  return segment(1, tb_bits / 8, tbs_lbrm / 8).value();
}

// Bit selection and interleaving of all code blocks. Arguments: Q_m, rv.
void rate_match_slot(benchmark::State& state, const RateMatchKernels* kernels) {
  const auto qm = static_cast<uint8_t>(state.range(0));
  const LdpcSegmentation s = segmentation(tb_of(qm).dl_bits, kDlLbrm);
  const LdpcRateMatching rm = rate_matching(s, static_cast<uint8_t>(state.range(1)), qm);
  AlignedVector<LdpcCodedBits> d(s.n_blocks);
  uint64_t word = 0;
  for (LdpcCodedBits& block : d) {
    for (uint64_t& w : block.words) {
      w = word += 0x9E3779B97F4A7C15;
    }
  }
  const uint32_t g_bits = kDlRe * qm;
  AlignedVector<uint8_t> g(g_bits / 8);
  run_and_count(state, g_bits, [&] {
    size_t at = 0;
    for (uint32_t r = 0; r < s.n_blocks; ++r) {
      const uint32_t e = rate_matched_bits(g_bits, qm, s.n_blocks, r);
      detail::rate_match(*kernels, rm, d[r], e, g.data(), at);
      at += e;
    }
    benchmark::DoNotOptimize(g.data());
    benchmark::ClobberMemory();
  });
  state.counters["blocks"] = s.n_blocks;
}

// Inverse and HARQ combining of all code blocks. The LLRs come from the demapper and are in the
// cache, the soft buffer is not: every call takes that of another HARQ process, and all of them
// together exceed the last level cache several times. Arguments: Q_m, rv, new_data.
void rate_dematch_slot(benchmark::State& state, const RateMatchKernels* kernels) {
  constexpr size_t kProcesses = 96;
  constexpr size_t kBuffer = 25344;
  const auto qm = static_cast<uint8_t>(state.range(0));
  const LdpcSegmentation s = segmentation(tb_of(qm).ul_bits, 0);
  const LdpcRateMatching rm = rate_matching(s, static_cast<uint8_t>(state.range(1)), qm);
  const uint32_t g_bits = kUlRe * qm;
  AlignedVector<int8_t> f(g_bits);
  for (size_t i = 0; i < f.size(); ++i) {
    f[i] = static_cast<int8_t>(i * 151 % 61);
  }
  AlignedVector<int8_t> llr(kProcesses * kMaxCb * kBuffer);
  size_t process = 0;
  run_and_count(state, g_bits, [&] {
    process = (process + 1) % kProcesses;
    int8_t* const buffers = &llr[process * kMaxCb * kBuffer];
    size_t at = 0;
    for (uint32_t r = 0; r < s.n_blocks; ++r) {
      const uint32_t e = rate_matched_bits(g_bits, qm, s.n_blocks, r);
      detail::rate_dematch(*kernels, rm, std::span(f).subspan(at, e), state.range(2) != 0,
                           buffers + r * kBuffer);
      at += e;
    }
    benchmark::DoNotOptimize(llr.data());
    benchmark::ClobberMemory();
  });
  state.counters["blocks"] = s.n_blocks;
}

// TB to g with the fastest kernels: TB CRC, segmentation, encoding, rate matching. Argument: rv.
void code_slot(benchmark::State& state) {
  std::vector<uint8_t> tb(tb_of(8).dl_bits / 8);
  for (size_t i = 0; i < tb.size(); ++i) {
    tb[i] = static_cast<uint8_t>(i * 151 + 7);
  }
  constexpr uint32_t kBits = kDlRe * 8;
  AlignedVector<uint8_t> g(kBits / 8);
  LdpcInfoBits c{};
  LdpcCodedBits d{};
  run_and_count(state, kBits, [&] {
    benchmark::DoNotOptimize(tb.data());
    const LdpcSegmentation s = segmentation(tb_of(8).dl_bits, kDlLbrm);
    const LdpcRateMatching rm = rate_matching(s, static_cast<uint8_t>(state.range(0)), 8);
    const uint32_t tb_crc = crc(tb_crc_type(s.tb_bits), tb.data(), s.tb_bits);
    size_t at = 0;
    for (uint32_t r = 0; r < s.n_blocks; ++r) {
      const uint32_t e = rate_matched_bits(kBits, 8, s.n_blocks, r);
      code_block(s, tb.data(), tb_crc, r, c);
      encode(s.base_graph, s.lifting_size, transmitted_rows(rm, e), c, d);
      rate_match(rm, d, e, g.data(), at);
      at += e;
    }
    benchmark::DoNotOptimize(g.data());
    benchmark::ClobberMemory();
  });
}
BENCHMARK(code_slot)->Arg(0)->Arg(2);

[[maybe_unused]] const bool registered = [] {
  for (const RateMatchKernels* kernels : detail::runnable_rate_match_kernels()) {
    const std::string path = std::string("/") + kernels->name;
    auto* match =
        benchmark::RegisterBenchmark(("rate_match" + path).c_str(), rate_match_slot, kernels);
    auto* dematch =
        benchmark::RegisterBenchmark(("rate_dematch" + path).c_str(), rate_dematch_slot, kernels);
    for (const int64_t qm : {2, 4, 6, 8}) {
      match->Args({qm, 0})->Args({qm, 2});
      dematch->Args({qm, 0, 1})->Args({qm, 2, 0});
    }
  }
  return true;
}();

}  // namespace
}  // namespace gstack::phy
