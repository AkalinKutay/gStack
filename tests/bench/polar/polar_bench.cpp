// Cycles of the DL encoders and the UCI decoders, and the block error rate of the list decoder.
//
//   phy_polar_bench --benchmark_filter=decode    kilocycles; "noise": no path passes the CRC
//   phy_polar_bench --benchmark_filter=bler      SNR and share of lost blocks
//   phy_polar_bench --benchmark_filter=false_alarm    share of noise that passes the CRC

#include <benchmark/benchmark.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <memory>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

#include "common/arch/arch.h"
#include "phy/crc/crc.h"
#include "phy/polar/encoder_uci.h"
#include "phy/polar/polar_scl.h"
#include "phy/polar/rate_match.h"
#include "phy/polar/short_block_kernels.h"

namespace {

using namespace gstack::phy;

struct Size {
  const char* name;
  size_t a_bits, e;
  // SNR at which a floating point list decoder loses one block in a hundred (phy.md 8.2).
  double snr_db;
};
constexpr Size kCodes[] = {{"a12_e64", 12, 64, -1.09},     {"a19_e128", 19, 128, -2.91},
                           {"a22_e288", 22, 288, -5.35},   {"a40_e160", 40, 160, -0.38},
                           {"a100_e512", 100, 512, -2.60}, {"a300_e1000", 300, 1000, -0.94}};
// PUCCH format 2 with 16 PRB and two symbols has E = 512; the largest UCI of phy/api is 256 bits.
constexpr Size kTimed[] = {{"a12_e64", 12, 64, 2},       {"a19_e128", 19, 128, 0},
                           {"a22_e288", 22, 288, -2},    {"a40_e160", 40, 160, 3},
                           {"a64_e288", 64, 288, 2},     {"a22_e512", 22, 512, -4},
                           {"a100_e512", 100, 512, 0},   {"a256_e512", 256, 512, 5},
                           {"a300_e1000", 300, 1000, 2}, {"a256_e8192", 256, 8192, -9}};

constexpr Size kNoise[] = {{"a12_e64", 12, 64, 0},
                           {"a19_e64", 19, 64, 0},
                           {"a20_e64", 20, 64, 0},
                           {"a40_e160", 40, 160, 0}};

std::vector<uint8_t> random_bytes(std::mt19937_64& random, size_t bits) {
  std::vector<uint8_t> bytes((bits + 7) / 8);
  for (uint8_t& byte : bytes) {
    byte = static_cast<uint8_t>(random());
  }
  if (bits % 8 != 0) {
    bytes.back() = static_cast<uint8_t>(bytes.back() & 0xFF00 >> bits % 8);
  }
  return bytes;
}

// One bit per axis of a QPSK symbol at E_s/N_0 = snr_db.
std::vector<int8_t> receive(std::mt19937_64& random, const Size& size,
                            const std::vector<uint8_t>& a, double snr_db) {
  std::vector<uint8_t> g((size.e + 7) / 8);
  if (!uci_polar_encode(a.data(), size.a_bits, size.e, g.data())) {
    throw std::invalid_argument("no code for this size");
  }
  const double snr = std::pow(10.0, snr_db / 10);
  std::normal_distribution<double> noise(0, 1 / std::sqrt(snr));
  std::vector<int8_t> llr(size.e);
  for (size_t i = 0; i < size.e; ++i) {
    const double sent = (g[i / 8] >> (7 - i % 8) & 1) != 0 ? -1.0 : 1.0;
    llr[i] = static_cast<int8_t>(
        std::lrint(std::clamp(16 * snr * (sent + noise(random)), -127.0, 127.0)));
  }
  return llr;
}

// Times single calls, because the interface promises a bound and not an average, in cycles: the
// frequency of the CPU is not fixed. A chain of dependent operations of one cycle each gives it.
class Calls {
 public:
  void start() noexcept { start_ = gstack::arch::ticks(); }
  void stop() {
    ticks_.push_back(static_cast<double>(gstack::arch::ticks() - start_));
    if (ticks_.size() % 64 == 0) {
      const uint64_t begin = gstack::arch::ticks();
      for (int i = 0; i < kLinks; ++i) {
        chain_ = std::rotl(chain_, 1) ^ 0x9E3779B97F4A7C15;
      }
      benchmark::DoNotOptimize(chain_);
      const auto ticks = static_cast<double>(gstack::arch::ticks() - begin);
      ticks_per_cycle_ = std::min(ticks_per_cycle_, ticks / (2 * kLinks));
    }
  }
  void report(benchmark::State& state) {
    std::sort(ticks_.begin(), ticks_.end());
    const auto kilocycles = [this](double quantile) {
      const auto last = static_cast<double>(ticks_.size() - 1);
      return ticks_[static_cast<size_t>(quantile * last)] / ticks_per_cycle_ / 1000;
    };
    state.counters["p50_kc"] = kilocycles(0.5);
    state.counters["p99_kc"] = kilocycles(0.99);
    state.counters["p99.9_kc"] = kilocycles(0.999);
  }

 private:
  static constexpr int kLinks = 2000;
  uint64_t start_ = 0;
  uint64_t chain_ = 1;
  double ticks_per_cycle_ = 1e9;
  std::vector<double> ticks_;
};

void decode_uci(benchmark::State& state, const Size& size, bool noise) {
  std::mt19937_64 random(1);
  std::vector<std::vector<int8_t>> blocks;
  for (int i = 0; i < 64; ++i) {
    const std::vector<uint8_t> a = random_bytes(random, size.a_bits);
    blocks.push_back(receive(random, size, a, size.snr_db));
    if (noise) {
      std::generate(blocks.back().begin(), blocks.back().end(),
                    [&] { return static_cast<int8_t>(static_cast<int>(random() % 255) - 127); });
    }
  }
  const auto decoder = std::make_unique<PolarSclDecoder>();
  std::array<uint8_t, 64> a{};
  Calls calls;
  size_t next = 0;
  for (auto _ : state) {
    const std::vector<int8_t>& llr = blocks[next++ % blocks.size()];
    calls.start();
    benchmark::DoNotOptimize(decoder->decode_uci(size.a_bits, size.e, llr.data(), a.data()));
    calls.stop();
    benchmark::ClobberMemory();
  }
  calls.report(state);
}

void bler(benchmark::State& state, const Size& size, double offset_db) {
  std::mt19937_64 random(2);
  const auto decoder = std::make_unique<PolarSclDecoder>();
  double lost = 0;
  double undetected = 0;
  for (auto _ : state) {
    state.PauseTiming();
    const std::vector<uint8_t> a = random_bytes(random, size.a_bits);
    const std::vector<int8_t> llr = receive(random, size, a, size.snr_db + offset_db);
    std::vector<uint8_t> decoded(a.size());
    state.ResumeTiming();
    const bool valid = decoder->decode_uci(size.a_bits, size.e, llr.data(), decoded.data());
    lost += valid && decoded == a ? 0 : 1;
    undetected += valid && decoded != a ? 1 : 0;
  }
  const auto blocks = static_cast<double>(state.iterations());
  state.counters["snr_db"] = size.snr_db + offset_db;
  state.counters["bler"] = lost / blocks;
  state.counters["undetected"] = undetected / blocks;
}

// Share of blocks of pure noise that pass the CRC, because one of eight paths is enough.
void false_alarm(benchmark::State& state, const Size& size) {
  std::mt19937_64 random(5);
  std::normal_distribution<double> noise(0, 16);
  const auto decoder = std::make_unique<PolarSclDecoder>();
  std::vector<int8_t> llr(size.e);
  std::array<uint8_t, 64> a{};
  double passed = 0;
  for (auto _ : state) {
    state.PauseTiming();
    std::generate(llr.begin(), llr.end(), [&] {
      return static_cast<int8_t>(std::lrint(std::clamp(noise(random), -127.0, 127.0)));
    });
    state.ResumeTiming();
    passed += decoder->decode_uci(size.a_bits, size.e, llr.data(), a.data()) ? 1 : 0;
  }
  state.counters["passed"] = passed / static_cast<double>(state.iterations());
}

// DCI from the payload to the bits for the scrambler, as the PDCCH encoder does it for every DCI.
void encode_dci(benchmark::State& state) {
  const auto a_bits = static_cast<size_t>(state.range(0));
  const auto e = static_cast<size_t>(state.range(1));
  std::mt19937_64 random(3);
  std::vector<uint8_t> c = random_bytes(random, a_bits + 24);
  std::vector<uint8_t> f(e / 8 + 1);
  for (auto _ : state) {
    benchmark::DoNotOptimize(c.data());
    benchmark::DoNotOptimize(crc(CrcType::Crc24C, c.data(), a_bits + 24));
    PolarCode code;
    benchmark::DoNotOptimize(make_polar_code(polar_dl_params(a_bits + 24, e), code));
    PolarBits d;
    polar_encode(code, c.data(), d);
    polar_rate_match(code, d, f.data());
    benchmark::DoNotOptimize(f.data());
    benchmark::ClobberMemory();
  }
}
BENCHMARK(encode_dci)->ArgsProduct({{12, 40, 70, 140}, {108, 216, 432, 864, 1728}});

void short_block(benchmark::State& state, const detail::ShortBlockKernels* kernels) {
  const auto k = static_cast<size_t>(state.range(0));
  std::mt19937_64 random(4);
  std::vector<int8_t> llr(static_cast<size_t>(state.range(1)));
  std::generate(llr.begin(), llr.end(),
                [&] { return static_cast<int8_t>(static_cast<int>(random() % 255) - 127); });
  for (auto _ : state) {
    benchmark::DoNotOptimize(llr.data());
    benchmark::DoNotOptimize(detail::short_block_decode(*kernels, llr, k));
  }
}

[[maybe_unused]] const bool registered = [] {
  for (const Size& size : kTimed) {
    for (const bool noise : {false, true}) {
      benchmark::RegisterBenchmark(
          ("decode/" + std::string(size.name) + (noise ? "/noise" : "/signal")).c_str(),
          [&size, noise](benchmark::State& state) { decode_uci(state, size, noise); })
          ->Iterations(20000);
    }
  }
  for (const Size& size : kCodes) {
    for (const int offset : {-2, 0, 2, 4}) {
      benchmark::RegisterBenchmark(
          ("bler/" + std::string(size.name) + "/" + std::to_string(offset)).c_str(),
          [&size, offset](benchmark::State& state) { bler(state, size, offset * 0.1); })
          ->Iterations(20000);
    }
  }
  for (const Size& size : kNoise) {
    benchmark::RegisterBenchmark(("false_alarm/" + std::string(size.name)).c_str(),
                                 [&size](benchmark::State& state) { false_alarm(state, size); })
        ->Iterations(100000);
  }
  for (const detail::ShortBlockKernels* kernels : detail::runnable_short_block_kernels()) {
    benchmark::RegisterBenchmark(("short_block/" + std::string(kernels->name)).c_str(), short_block,
                                 kernels)
        ->ArgsProduct({{3, 6, 11}, {32, 64, 512}});
  }
  return true;
}();

}  // namespace
