// OfdmDemodulator against the vectors of tests/reference, which are quantized here, and against the
// defining sum in double precision. The paths of GSTACK_SIMD run one after the other
// (CMakeLists.txt).

#include "phy/ofdm/demodulator.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "common/rt/guard.h"
#include "phy/common/frequency.h"
#include "tests/common/rt_guard/require.h"
#include "tests/phy/ofdm/ofdm_test_util.h"
#include "tests/vectors/io/vector_file.h"

GSTACK_REQUIRE_RT_GUARD();

namespace gstack::phy {
namespace {

using vectors::Case;
using vectors::VectorFile;

constexpr double kFullScale = 32'768;

OfdmDemodulator& demodulator() {
  static OfdmDemodulator instance(2048, FftPlanning::Estimated);
  return instance;
}

std::vector<cf32> demodulate(const OfdmRxTables& tables, size_t slot, size_t l,
                             std::span<const cs16> samples) {
  std::vector<cf32> out(tables.n_subcarriers);
  const rt::RtScope scope;
  demodulator().demodulate_symbol(tables, slot, l, samples, out);
  return out;
}

// A case of the vectors as an ADC would deliver it.
struct Received {
  OfdmConfig config;
  size_t n_symbols, slot_length;
  double amplitude;            // LSB per unit of the vectors
  std::vector<cs16> samples;   // whole slots from the start of a subframe
  std::span<const cf32> grid;  // of the vectors

  std::span<const cs16> slot(size_t symbol) const {
    return std::span(samples).subspan(symbol / kSymbolsPerSlot * slot_length, slot_length);
  }
  std::span<const cf32> sent(size_t symbol) const {
    const size_t n_subcarriers = grid.size() / n_symbols;
    return grid.subspan(symbol * n_subcarriers, n_subcarriers);
  }
};

// delay: samples by which the signal arrives late; zeros move in.
Received receive(const Case& c, double rms, ptrdiff_t delay = 0) {
  const std::span<const cf32> sent = c["samples"].array<cf32>();
  double power = 0;
  for (const cf32 x : sent) {
    power += std::norm(cf64(x));
  }
  Received result{.config = config_of(c),
                  .n_symbols = c["grid"].shape()[0],
                  .slot_length = slot_samples(static_cast<size_t>(c["fft_size"].integer())),
                  .amplitude = rms / std::sqrt(power / static_cast<double>(sent.size())),
                  .samples = {},
                  .grid = c["grid"].array<cf32>()};
  result.samples.resize(kSlotsPerSubframe * result.slot_length);
  for (size_t i = 0; i < result.samples.size(); ++i) {
    const ptrdiff_t from = static_cast<ptrdiff_t>(i) - delay;
    if (from >= 0 && from < static_cast<ptrdiff_t>(sent.size())) {
      result.samples[i] = quantize(result.amplitude * cf64(sent[static_cast<size_t>(from)]));
    }
  }
  return result;
}

// Two parts of 1/12 LSB^2 each, spread evenly over the DFT.
double quantization_noise(size_t fft_size) {
  return 1.0 / 6 / static_cast<double>(fft_size) / (kFullScale * kFullScale);
}

const std::vector<std::string> kFiles = {"ofdm/ofdm_20mhz.vec", "ofdm/ofdm_40mhz.vec"};

// What remains against the grid of the vectors is the noise of the quantization, and nothing more.
TEST(OfdmDemodulator, EqualsTheVectors) {
  size_t symbols = 0;
  for (const std::string& name : kFiles) {
    const VectorFile file = VectorFile::open(name);
    for (const Case& c : file.cases()) {
      const Received r = receive(c, 5'000);
      for (const float advance : {0.0F, 0.5F, 1.0F}) {
        const OfdmRxTables tables = make_rx_tables(r.config, advance);
        double noise = 0;
        double largest = 0;
        for (size_t symbol = 0; symbol < r.n_symbols; ++symbol) {
          const std::vector<cf32> out = demodulate(tables, symbol / kSymbolsPerSlot,
                                                   symbol % kSymbolsPerSlot, r.slot(symbol));
          for (size_t k = 0; k < out.size(); ++k) {
            const cf64 expected = r.amplitude / kFullScale * cf64(r.sent(symbol)[k]);
            const double error = std::norm(cf64(out[k]) - expected);
            noise += error;
            largest = std::max(largest, error);
          }
          ++symbols;
        }
        noise /= static_cast<double>(r.grid.size());
        const double floor = quantization_noise(r.config.fft_size);
        // Single elements give periodic signals, whose quantization errors are not noise: they add
        // up in a few elements.
        const double periodic = c.name() == "single_elements" ? 4 : 1;
        EXPECT_LE(noise, 1.1 * periodic * floor) << name << ' ' << c.name();
        EXPECT_LE(largest, 20 * periodic * periodic * floor) << name << ' ' << c.name();
      }
    }
  }
  EXPECT_EQ(symbols, 3U * 2 * (28 + 8 + 6));
}

// The same samples through the defining sum: the error of the demodulator itself.
TEST(OfdmDemodulator, EqualsTheDefinition) {
  for (const std::string& name : kFiles) {
    const VectorFile file = VectorFile::open(name);
    const Received r = receive(file["subframe"], 5'000);
    const OfdmRxTables tables = make_rx_tables(r.config, 0);
    Evm evm;
    for (const size_t symbol : {0U, 1U, 14U, 27U}) {
      const size_t l = symbol % kSymbolsPerSlot;
      const size_t size = r.config.fft_size;
      const auto window = r.slot(symbol).subspan(symbol_start(size, l) + cp_samples(size, l), size);
      std::vector<cf64> useful(size);
      std::ranges::transform(window, useful.begin(), to_cf64);
      const std::vector<cf64> expected = reference_subcarriers(useful, tables.n_subcarriers);
      const cf64 factor = std::conj(phase_compensation(r.config.carrier_hz, symbol)) / kFullScale;
      const std::vector<cf32> out = demodulate(tables, symbol / kSymbolsPerSlot, l, r.slot(symbol));
      for (size_t k = 0; k < out.size(); ++k) {
        evm.add(out[k], factor * expected[k]);
      }
    }
    EXPECT_LE(evm.value(), 5e-7) << name;
  }
}

// The units of make_rx_tables(): an element of amplitude a is a tone of that part of full scale.
TEST(OfdmDemodulator, CountsInFullScale) {
  const OfdmConfig config{.n_rb = 51, .fft_size = 768, .carrier_hz = 0};
  std::vector<cs16> samples(11'520);
  constexpr size_t kSubcarrier = 306 + 64;  // 12 samples per period
  for (size_t i = 0; i < samples.size(); ++i) {
    // Phase 0 where the useful part of symbol 5 begins.
    const auto n =
        static_cast<double>(i) - static_cast<double>(symbol_start(768, 5) + cp_samples(768, 5));
    samples[i] = quantize(std::polar(8'192.0, 2 * std::numbers::pi * n / 12));
  }
  const std::vector<cf32> out = demodulate(make_rx_tables(config), 3, 5, samples);
  EXPECT_LE(std::abs(out[kSubcarrier] - cf32(0.25F)), 1e-5F);
  for (size_t k = 0; k < out.size(); ++k) {
    if (k != kSubcarrier) {
      EXPECT_LE(std::abs(out[k]), 1e-5F) << k;
    }
  }
}

// Mean error against the grid of the vectors behind a delay, which turns subcarrier k, counted from
// the centre, by exp(-j * 2 * pi * k * delay / N).
double error_behind_delay(const Case& c, float advance, ptrdiff_t delay, size_t symbol) {
  const Received r = receive(c, 5'000, delay);
  const OfdmRxTables tables = make_rx_tables(r.config, advance);
  const std::vector<cf32> out =
      demodulate(tables, symbol / kSymbolsPerSlot, symbol % kSymbolsPerSlot, r.slot(symbol));
  Evm evm;
  const size_t half = out.size() / 2;
  for (size_t k = 0; k < out.size(); ++k) {
    const double turns = (static_cast<double>(k) - static_cast<double>(half)) *
                         static_cast<double>(delay) / r.config.fft_size;
    evm.add(out[k], std::polar(r.amplitude / kFullScale, -2 * std::numbers::pi * turns) *
                        cf64(r.sent(symbol)[k]));
  }
  return evm.value();
}

// The window accepts echoes from -advance to CP - advance samples and no others: beyond them, one
// sample of a neighbour enters. That is the position of the window, to the sample.
TEST(OfdmDemodulator, WindowPosition) {
  struct Limits {
    size_t symbol;
    float advance;
    ptrdiff_t early, late;
  };
  constexpr Limits k20MHz[] = {{1, 0.5F, 27, 27}, {14, 0.5F, 33, 33}, {5, 0, 0, 54},
                               {7, 1, 54, 0},     {14, 0, 0, 66},     {14, 1, 66, 0}};
  // Not symbol 1: the sample in front of its CP happens to equal the one whose place it takes.
  constexpr Limits k40MHz[] = {{2, 0.5F, 54, 54}, {14, 0.5F, 66, 66}, {26, 0.25F, 27, 81}};
  const VectorFile file20 = VectorFile::open(kFiles[0]);
  const VectorFile file40 = VectorFile::open(kFiles[1]);
  const auto check = [](const Case& c, const Limits& limits) {
    const auto error = [&](ptrdiff_t delay) {
      return error_behind_delay(c, limits.advance, delay, limits.symbol);
    };
    // Quantization: 1 / sqrt(6) LSB in the band of the signal against 5000 LSB.
    constexpr double kClean = 1.2e-4;
    EXPECT_LE(error(0), kClean) << limits.symbol << ' ' << limits.advance;
    EXPECT_LE(error(-limits.early), kClean) << limits.symbol << ' ' << limits.advance;
    EXPECT_LE(error(limits.late), kClean) << limits.symbol << ' ' << limits.advance;
    EXPECT_GE(error(-limits.early - 1), 10 * kClean) << limits.symbol << ' ' << limits.advance;
    EXPECT_GE(error(limits.late + 1), 10 * kClean) << limits.symbol << ' ' << limits.advance;
  };
  for (const Limits& limits : k20MHz) {
    check(file20["subframe"], limits);
  }
  for (const Limits& limits : k40MHz) {
    check(file40["subframe"], limits);
  }
}

// Half a turn between the slots of a subframe; tables_test.cpp says why the vectors have none.
TEST(OfdmDemodulator, UsesThePhaseOfTheSlot) {
  const VectorFile file = VectorFile::open(kFiles[0]);
  const Received r = receive(file["subframe"], 5'000);
  const OfdmRxTables tables =
      make_rx_tables({.n_rb = 51, .fft_size = 768, .carrier_hz = arfcn_to_hz(640'001)});
  for (const size_t l : {0U, 5U, 13U}) {
    const std::vector<cf32> even = demodulate(tables, 0, l, r.slot(0));
    const std::vector<cf32> odd = demodulate(tables, 1, l, r.slot(0));
    Evm sum;
    for (size_t k = 0; k < even.size(); ++k) {
      sum.add(-cf64(odd[k]), even[k]);
    }
    EXPECT_LE(sum.value(), 5e-7) << l;
    EXPECT_EQ(demodulate(tables, 18, l, r.slot(0)), even) << l;
    EXPECT_EQ(demodulate(tables, 19, l, r.slot(0)), odd) << l;
  }
}

TEST(OfdmDemodulator, ReadsOnlyItsSymbol) {
  const VectorFile file = VectorFile::open(kFiles[0]);
  const Received r = receive(file["subframe"], 5'000);
  const OfdmRxTables tables = make_rx_tables(r.config);
  const size_t size = r.config.fft_size;
  for (const size_t symbol : {0U, 13U, 15U}) {
    const size_t l = symbol % kSymbolsPerSlot;
    const size_t slot = symbol / kSymbolsPerSlot;
    const std::vector<cf32> expected = demodulate(tables, slot, l, r.slot(symbol));
    std::vector<cs16> only(r.slot_length, cs16{31'000, -31'000});
    const size_t begin = symbol_start(size, l);
    std::ranges::copy(r.slot(symbol).subspan(begin, cp_samples(size, l) + size),
                      only.begin() + static_cast<ptrdiff_t>(begin));
    EXPECT_EQ(demodulate(tables, slot, l, only), expected) << symbol;
  }
}

TEST(OfdmDemodulatorDeathTest, ChecksItsArguments) {
  const OfdmRxTables tables = make_rx_tables({.n_rb = 51, .fft_size = 768, .carrier_hz = 0});
  const std::vector<cs16> samples(11'520);
  std::vector<cf32> subcarriers(612);
  OfdmDemodulator& d = demodulator();
  EXPECT_DEATH(d.demodulate_symbol(tables, 0, 14, samples, subcarriers), "fatal");
  EXPECT_DEATH(d.demodulate_symbol(tables, 0, 0, std::span(samples).first(11'519), subcarriers),
               "fatal");
  EXPECT_DEATH(d.demodulate_symbol(tables, 0, 0, samples, std::span(subcarriers).first(611)),
               "fatal");
}

TEST(OfdmDemodulatorDeathTest, HasNoPlanAboveItsLimit) {
  OfdmDemodulator small(768, FftPlanning::Estimated);
  const OfdmRxTables tables = make_rx_tables({.n_rb = 106, .fft_size = 1536, .carrier_hz = 0});
  const std::vector<cs16> samples(23'040);
  std::vector<cf32> subcarriers(1272);
  EXPECT_DEATH(small.demodulate_symbol(tables, 0, 0, samples, subcarriers), "size <= in_.size");
}

}  // namespace
}  // namespace gstack::phy
