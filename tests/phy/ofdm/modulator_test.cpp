// OfdmModulator against the vectors of tests/reference and, for the EVM, the test models of
// TS 38.141-1. The paths of GSTACK_SIMD run one after the other (CMakeLists.txt).

#include "phy/ofdm/modulator.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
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

constexpr float kRmsDbfs = -14;  // phy.md 2.5
constexpr cs16 kUntouched{12'345, -12'345};

OfdmModulator& modulator() {
  static OfdmModulator instance(2048, FftPlanning::Estimated);
  return instance;
}

// LSB per unit of the vectors: unit power in every subcarrier gives rms_dbfs.
double amplitude_of(const OfdmConfig& config, float rms_dbfs) {
  return 32'768 * std::pow(10.0, static_cast<double>(rms_dbfs) / 20) /
         std::sqrt(12.0 * config.n_rb);
}

struct Modulated {
  std::vector<cs16> samples;  // whole slots from the start of a subframe
  uint32_t clipped = 0;
  size_t used = 0;  // samples of the symbols modulated
};

Modulated modulate(const Case& c, float rms_dbfs) {
  const OfdmConfig config = config_of(c);
  const OfdmTxTables tables = make_tx_tables(config, rms_dbfs);
  const std::span<const cf32> grid = c["grid"].array<cf32>();
  const size_t n_symbols = c["grid"].shape()[0];
  const size_t slot_length = slot_samples(config.fft_size);
  Modulated result;
  result.samples.assign(kSlotsPerSubframe * slot_length, kUntouched);
  for (size_t symbol = 0; symbol < n_symbols; ++symbol) {
    const size_t slot = symbol / kSymbolsPerSlot;
    const size_t l = symbol % kSymbolsPerSlot;
    const auto subcarriers = grid.subspan(symbol * tables.n_subcarriers, tables.n_subcarriers);
    const auto samples = std::span(result.samples).subspan(slot * slot_length, slot_length);
    const rt::RtScope scope;
    result.clipped += modulator().modulate_symbol(tables, slot, l, subcarriers, samples);
    result.used = slot * slot_length + symbol_start(config.fft_size, l) +
                  cp_samples(config.fft_size, l) + config.fft_size;
  }
  return result;
}

const std::vector<std::string> kFiles = {"ofdm/ofdm_20mhz.vec", "ofdm/ofdm_40mhz.vec"};

// The largest distance is half a step of the rounding and the error of single precision: the
// samples have some 2^14 LSB at the peaks.
TEST(OfdmModulator, EqualsTheVectors) {
  size_t cases = 0;
  for (const std::string& name : kFiles) {
    const VectorFile file = VectorFile::open(name);
    for (const Case& c : file.cases()) {
      const std::span<const cf32> expected = c["samples"].array<cf32>();
      const double amplitude = amplitude_of(config_of(c), kRmsDbfs);
      const Modulated result = modulate(c, kRmsDbfs);
      ASSERT_EQ(result.used, expected.size());
      EXPECT_EQ(result.clipped, 0U);
      double largest = 0;
      for (size_t i = 0; i < expected.size(); ++i) {
        const cf64 error = to_cf64(result.samples[i]) - amplitude * cf64(expected[i]);
        largest = std::max({largest, std::abs(error.real()), std::abs(error.imag())});
      }
      EXPECT_LE(largest, 0.51) << name << ' ' << c.name();
      for (size_t i = result.used; i < result.samples.size(); ++i) {
        ASSERT_EQ(result.samples[i], kUntouched) << name << ' ' << c.name() << " sample " << i;
      }
      ++cases;
    }
  }
  EXPECT_EQ(cases, 6U);
}

// Driven far too high: the counter gives the samples of the vector that are out of range, the CP
// included, and these samples stay at the limits instead of wrapping around.
TEST(OfdmModulator, LimitsAndCountsSamplesOutOfRange) {
  for (const std::string& name : kFiles) {
    const VectorFile file = VectorFile::open(name);
    const Case& c = file["subframe"];
    const std::span<const cf32> expected = c["samples"].array<cf32>();
    for (const float rms_dbfs : {-9.0F, -3.0F, 3.0F}) {
      const double amplitude = amplitude_of(config_of(c), rms_dbfs);
      const Modulated result = modulate(c, rms_dbfs);
      // Single precision decides about samples that are this close to a limit.
      constexpr double kMargin = 0.05;
      uint32_t at_least = 0;
      uint32_t at_most = 0;
      for (size_t i = 0; i < expected.size(); ++i) {
        const cf64 x = amplitude * cf64(expected[i]);
        const double beyond = std::max(
            {x.real() - 32'767, x.imag() - 32'767, -32'768 - x.real(), -32'768 - x.imag()});
        at_least += beyond > kMargin ? 1 : 0;
        at_most += beyond > -kMargin ? 1 : 0;
        const cs16 nearest = quantize(x);
        ASSERT_LE(std::abs(result.samples[i].i - nearest.i), 1) << name << " sample " << i;
        ASSERT_LE(std::abs(result.samples[i].q - nearest.q), 1) << name << " sample " << i;
      }
      EXPECT_GT(at_least, 0U) << name << ' ' << rms_dbfs;
      EXPECT_GE(result.clipped, at_least) << name << ' ' << rms_dbfs;
      EXPECT_LE(result.clipped, at_most) << name << ' ' << rms_dbfs;
    }
  }
}

TEST(OfdmModulator, SlotHasZerosInInactiveSymbols) {
  const VectorFile file = VectorFile::open("ofdm/ofdm_20mhz.vec");
  const Case& c = file["subframe"];
  const std::span<const cf32> source = c["grid"].array<cf32>();
  const OfdmTxTables tables = make_tx_tables(config_of(c), kRmsDbfs);
  const Modulated expected = modulate(c, kRmsDbfs);
  const size_t slot_length = slot_samples(tables.fft_size);

  // Antenna 1 of a grid that is allocated for 40 MHz holds the slot, antenna 0 something else.
  ResourceGrid grid(2, 106);
  grid.resize(2, 51);
  for (const size_t slot : {0U, 1U, 18U, 19U}) {
    const size_t parity = slot % 2;
    for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
      std::ranges::fill(grid.symbol(0, l), cf32{1, 1});
      const auto from = source.subspan((parity * kSymbolsPerSlot + l) * tables.n_subcarriers,
                                       tables.n_subcarriers);
      std::ranges::copy(from, grid.symbol(1, l).begin());
    }
    // Full slot, the DL part of the special slot of 7D1S2U and of DDDSU (phy.md 1.5), nothing,
    // some.
    for (const uint16_t mask : std::array<uint16_t, 5>{0x3FFF, 0x003F, 0x03FF, 0x0000, 0x2A51}) {
      std::vector<cs16> samples(slot_length, kUntouched);
      uint32_t clipped = 0;
      {
        const rt::RtScope scope;
        clipped = modulator().modulate_slot(tables, slot, grid, 1, mask, samples);
      }
      EXPECT_EQ(clipped, 0U);
      for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
        const size_t begin = symbol_start(tables.fft_size, l);
        const size_t end = begin + cp_samples(tables.fft_size, l) + tables.fft_size;
        for (size_t i = begin; i < end; ++i) {
          const cs16 wanted =
              (mask >> l & 1) != 0 ? expected.samples[parity * slot_length + i] : cs16{};
          ASSERT_EQ(samples[i], wanted) << "slot " << slot << " mask " << mask << " sample " << i;
        }
      }
    }
  }
}

// Half a turn between the slots of a subframe; tables_test.cpp says why the vectors have none.
TEST(OfdmModulator, UsesThePhaseOfTheSlot) {
  const VectorFile file = VectorFile::open("ofdm/ofdm_20mhz.vec");
  const std::span<const cf32> source = file["subframe"]["grid"].array<cf32>();
  const OfdmTxTables tables =
      make_tx_tables({.n_rb = 51, .fft_size = 768, .carrier_hz = arfcn_to_hz(640'001)}, kRmsDbfs);
  const auto run = [&](size_t slot, size_t l) {
    std::vector<cs16> samples(slot_samples(tables.fft_size));
    modulator().modulate_symbol(tables, slot, l, source.first(tables.n_subcarriers), samples);
    return samples;
  };
  for (const size_t l : {0U, 5U, 13U}) {
    const std::vector<cs16> even = run(0, l);
    const std::vector<cs16> odd = run(1, l);
    ASSERT_NE(even, std::vector<cs16>(even.size()));
    for (size_t i = 0; i < even.size(); ++i) {
      ASSERT_LE(std::abs(even[i].i + odd[i].i), 1) << "symbol " << l << " sample " << i;
      ASSERT_LE(std::abs(even[i].q + odd[i].q), 1) << "symbol " << l << " sample " << i;
    }
    EXPECT_EQ(run(18, l), even) << l;
    EXPECT_EQ(run(19, l), odd) << l;
  }
}

TEST(OfdmModulator, AddsUpTheClippedSamplesOfASlot) {
  const VectorFile file = VectorFile::open("ofdm/ofdm_40mhz.vec");
  const Case& c = file["subframe"];
  const std::span<const cf32> source = c["grid"].array<cf32>();
  const OfdmTxTables tables = make_tx_tables(config_of(c), 0);
  ResourceGrid grid(1, 106);
  std::vector<cs16> samples(slot_samples(tables.fft_size));
  uint32_t sum = 0;
  for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
    std::ranges::copy(source.subspan(l * tables.n_subcarriers, tables.n_subcarriers),
                      grid.symbol(0, l).begin());
    sum += modulator().modulate_symbol(tables, 0, l, grid.symbol(0, l), samples);
  }
  EXPECT_GT(sum, 0U);
  EXPECT_EQ(modulator().modulate_slot(tables, 0, grid, 0, 0x3FFF, samples), sum);
}

// 12 bits per part, the wire format of 40 MHz (platform.md 1.2).
cs16 to_sc12(cs16 x) {
  const auto part = [](int16_t value) {
    return static_cast<int16_t>(std::clamp((value + 8) >> 4, -2048, 2047) * 16);
  };
  return {part(x.i), part(x.q)};
}

// EVM of the test models at the default level. The receiver is the sum of reference_subcarriers();
// it knows level and phase, which TS 38.104 Annex B would let it estimate.
TEST(OfdmModulator, EvmOfTheTestModels) {
  // TS 38.104 V17.23.0 Table 6.5.2.2-1, for Qm = 2, 4, 6, 8.
  constexpr double kLimit[] = {0.175, 0.125, 0.08, 0.035};
  const VectorFile file = VectorFile::open("downlink/nr_fr1_tm.vec");
  Evm total;
  Evm total_sc12;
  size_t models[4] = {};
  for (const Case& c : file.cases()) {
    const auto n_rb = static_cast<uint16_t>(c["n_rb"].integer());
    const OfdmConfig config{.n_rb = n_rb,
                            .fft_size = static_cast<uint16_t>(n_rb == 51 ? 768 : 1536),
                            .carrier_hz = arfcn_to_hz(632'628)};
    const OfdmTxTables tables = make_tx_tables(config, kRmsDbfs);
    const std::span<const cf32> grid = c["grid"].array<cf32>();
    const auto slot = static_cast<size_t>(c["slot"].integer());
    std::vector<cs16> samples(slot_samples(config.fft_size));
    Evm evm;
    Evm evm_sc12;
    ASSERT_EQ(c["first_symbol"].integer(), 0);
    for (size_t l = 0; l < c["grid"].shape()[0]; ++l) {
      const auto ideal = grid.subspan(l * tables.n_subcarriers, tables.n_subcarriers);
      ASSERT_EQ(modulator().modulate_symbol(tables, slot, l, ideal, samples), 0U) << c.name();

      const size_t useful = symbol_start(config.fft_size, l) + cp_samples(config.fft_size, l);
      std::vector<cf64> sc16(config.fft_size);
      std::vector<cf64> sc12(config.fft_size);
      for (size_t n = 0; n < sc16.size(); ++n) {
        sc16[n] = to_cf64(samples[useful + n]);
        sc12[n] = to_cf64(to_sc12(samples[useful + n]));
      }
      const cf64 factor =
          amplitude_of(config, kRmsDbfs) *
          phase_compensation(config.carrier_hz, slot % kSlotsPerSubframe * kSymbolsPerSlot + l);
      const std::vector<cf64> received = reference_subcarriers(sc16, tables.n_subcarriers);
      const std::vector<cf64> received_sc12 = reference_subcarriers(sc12, tables.n_subcarriers);
      for (size_t k = 0; k < ideal.size(); ++k) {
        if (ideal[k] != cf32{}) {
          evm.add(received[k] / factor, ideal[k]);
          evm_sc12.add(received_sc12[k] / factor, ideal[k]);
        }
      }
    }
    const std::span<const uint8_t> qm = c["user_qm"].array<uint8_t>();
    const size_t highest = *std::ranges::max_element(qm) / 2U - 1;
    ++models[highest];
    // The modulator may take next to nothing of what is left for the radio.
    EXPECT_LE(evm.value(), kLimit[highest] / 100) << c.name();
    EXPECT_LE(evm_sc12.value(), kLimit[highest] / 10) << c.name();
    if (c.name().starts_with("tm3.1a/")) {
      total.add(evm);
      total_sc12.add(evm_sc12);
    }
  }
  for (const size_t count : models) {
    EXPECT_GT(count, 0U);
  }
  RecordProperty("evm_256qam_percent", std::to_string(100 * total.value()));
  RecordProperty("evm_256qam_sc12_percent", std::to_string(100 * total_sc12.value()));
}

TEST(OfdmModulatorDeathTest, ChecksItsArguments) {
  const OfdmConfig config{.n_rb = 51, .fft_size = 768, .carrier_hz = 0};
  const OfdmTxTables tables = make_tx_tables(config, kRmsDbfs);
  const std::vector<cf32> subcarriers(612);
  std::vector<cs16> samples(11'520);
  const ResourceGrid wide(1, 106);
  const ResourceGrid grid(1, 51);
  OfdmModulator& m = modulator();
  EXPECT_DEATH(m.modulate_symbol(tables, 0, 14, subcarriers, samples), "fatal");
  EXPECT_DEATH(m.modulate_symbol(tables, 0, 0, std::span(subcarriers).first(600), samples),
               "fatal");
  EXPECT_DEATH(m.modulate_symbol(tables, 0, 0, subcarriers, std::span(samples).first(11'519)),
               "fatal");
  EXPECT_DEATH(m.modulate_slot(tables, 0, wide, 0, 1, samples), "fatal");
  EXPECT_DEATH(m.modulate_slot(tables, 0, grid, 0, 0x4000, samples), "fatal");
  EXPECT_DEATH(m.modulate_slot(tables, 0, grid, 0, 0, std::span(samples).first(11'519)), "fatal");
  EXPECT_DEATH(OfdmModulator(1000, FftPlanning::Estimated), "fatal");
}

TEST(OfdmModulatorDeathTest, HasNoPlanAboveItsLimit) {
  OfdmModulator small(768, FftPlanning::Estimated);
  const OfdmTxTables tables =
      make_tx_tables({.n_rb = 106, .fft_size = 1536, .carrier_hz = 0}, kRmsDbfs);
  const std::vector<cf32> subcarriers(1272);
  std::vector<cs16> samples(23'040);
  EXPECT_DEATH(small.modulate_symbol(tables, 0, 0, subcarriers, samples), "size <= in_.size");
}

}  // namespace
}  // namespace gstack::phy
