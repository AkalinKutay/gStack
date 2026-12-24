// Symbol timing, phase compensation and levels, against the vectors of tests/reference and numbers
// of phy.md 1.2.

#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <limits>
#include <span>
#include <utility>

#include "common/rt/guard.h"
#include "phy/common/frequency.h"
#include "phy/ofdm/ofdm_tables.h"
#include "tests/phy/ofdm/ofdm_test_util.h"
#include "tests/vectors/io/vector_file.h"

namespace gstack::phy {
namespace {

using vectors::VectorFile;

constexpr OfdmConfig k20MHz{.n_rb = 51, .fft_size = 768, .carrier_hz = arfcn_to_hz(632'628)};
constexpr OfdmConfig k40MHz{.n_rb = 106, .fft_size = 1536, .carrier_hz = arfcn_to_hz(640'000)};

TEST(SymbolTiming, MatchesTheDocument) {  // phy.md 1.2
  EXPECT_EQ(cp_samples(768, 0), 66U);
  EXPECT_EQ(cp_samples(768, 1), 54U);
  EXPECT_EQ(cp_samples(768, 13), 54U);
  EXPECT_EQ(cp_samples(1536, 0), 132U);
  EXPECT_EQ(cp_samples(1536, 7), 108U);
  EXPECT_EQ(slot_samples(768), 11'520U);
  EXPECT_EQ(slot_samples(1536), 23'040U);
}

TEST(SymbolTiming, SymbolsFillTheSlotWithoutGaps) {
  for (const size_t size : kOfdmFftSizes) {
    size_t next = 0;
    for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
      EXPECT_EQ(symbol_start(size, l), next) << size << " symbol " << l;
      next += cp_samples(size, l) + size;
    }
    EXPECT_EQ(next, slot_samples(size)) << size;
  }
}

TEST(SymbolTiming, EqualsTheVectors) {
  size_t symbols = 0;
  for (const char* name : {"ofdm/ofdm_20mhz.vec", "ofdm/ofdm_40mhz.vec"}) {
    const VectorFile file = VectorFile::open(name);
    for (const auto& c : file.cases()) {
      const std::span<const uint16_t> cp = c["cp"].array<uint16_t>();
      for (size_t symbol = 0; symbol < cp.size(); ++symbol) {
        const auto size = static_cast<size_t>(c["fft_size"].integer());
        EXPECT_EQ(cp_samples(size, symbol % kSymbolsPerSlot), cp[symbol])
            << name << ' ' << c.name() << " symbol " << symbol;
        ++symbols;
      }
    }
  }
  EXPECT_EQ(symbols, 2U * (28 + 8 + 6));
}

TEST(PhaseCompensation, EqualsTheVectors) {
  const VectorFile file = VectorFile::open("ofdm/phase.vec");
  ASSERT_EQ(file.cases().size(), 6U);
  for (const auto& c : file.cases()) {
    const int64_t carrier_hz = arfcn_to_hz(static_cast<uint32_t>(c["arfcn"].integer()));
    ASSERT_EQ(carrier_hz, c["f0_hz"].integer());
    const std::span<const cf64> phase = c["phase"].array<cf64>();
    ASSERT_EQ(phase.size(), kSymbolsPerSubframe);
    for (size_t symbol = 0; symbol < phase.size(); ++symbol) {
      EXPECT_LE(std::abs(phase_compensation(carrier_hz, symbol) - phase[symbol]), 1e-14)
          << c.name() << " symbol " << symbol;
    }
  }
}

// A slot of 0.5 ms holds f0 / 2000 turns: a whole number for the even ARFCNs of a cell (phy.md 1.3)
// and thus of the vectors, half a turn more for odd ones. Only those tell the two slots apart.
TEST(PhaseCompensation, SecondSlotOfAnOddArfcnIsTurnedByHalf) {
  for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
    for (const auto& [arfcn, sign] : {std::pair{640'000U, 1.0}, std::pair{640'001U, -1.0}}) {
      const int64_t carrier_hz = arfcn_to_hz(arfcn);
      EXPECT_LE(std::abs(phase_compensation(carrier_hz, kSymbolsPerSlot + l) -
                         sign * phase_compensation(carrier_hz, l)),
                1e-14)
          << arfcn << " symbol " << l;
    }
  }
}

TEST(PhaseCompensation, IsOneAtFrequencyZero) {
  for (size_t symbol = 0; symbol < kSymbolsPerSubframe; ++symbol) {
    EXPECT_EQ(phase_compensation(0, symbol), cf64(1)) << symbol;
  }
}

// -14 dBFS: 32768 * 10^(-0.7) = 6538.08, divided by the root of 612 and 1272.
TEST(OfdmTables, TransmitFactorHoldsLevelAndPhase) {
  for (const auto& [config, amplitude] : {std::pair{k20MHz, 264.286}, std::pair{k40MHz, 183.319}}) {
    const OfdmTxTables tables = [&config = config] {
      const rt::RtScope scope;  // l1-dl builds them (phy.md 6.4)
      return make_tx_tables(config, -14);
    }();
    EXPECT_EQ(tables.n_subcarriers, 12 * config.n_rb);
    EXPECT_EQ(tables.fft_size, config.fft_size);
    for (size_t symbol = 0; symbol < kSymbolsPerSubframe; ++symbol) {
      const cf64 expected = amplitude * phase_compensation(config.carrier_hz, symbol);
      EXPECT_LE(std::abs(cf64(tables.factor[symbol]) - expected), 1e-3) << symbol;
    }
  }
}

TEST(OfdmTables, ReceiveFactorUndoesThePhase) {
  const OfdmRxTables tables = [] {
    const rt::RtScope scope;
    return make_rx_tables(k40MHz);
  }();
  EXPECT_EQ(tables.n_subcarriers, 1272);
  EXPECT_EQ(tables.fft_size, 1536);
  for (size_t symbol = 0; symbol < kSymbolsPerSubframe; ++symbol) {
    const cf64 product = cf64(tables.factor[symbol]) * 32'768.0 * 1536.0 *
                         phase_compensation(k40MHz.carrier_hz, symbol);
    EXPECT_LE(std::abs(product - 1.0), 1e-6) << symbol;
  }
}

TEST(OfdmTables, WindowOpensInsideTheCp) {
  const OfdmRxTables half = make_rx_tables(k20MHz);
  EXPECT_EQ(half.first_advance, 33);
  EXPECT_EQ(half.advance, 27);
  const OfdmRxTables end = make_rx_tables(k20MHz, 0);
  EXPECT_EQ(end.first_advance, 0);
  EXPECT_EQ(end.advance, 0);
  const OfdmRxTables start = make_rx_tables(k40MHz, 1);
  EXPECT_EQ(start.first_advance, 132);
  EXPECT_EQ(start.advance, 108);
}

TEST(OfdmConfig, Limits) {
  static_assert(is_valid(k20MHz) && is_valid(k40MHz));
  const auto with = [](uint16_t n_rb, uint16_t fft_size, int64_t carrier_hz) {
    return is_valid({.n_rb = n_rb, .fft_size = fft_size, .carrier_hz = carrier_hz});
  };
  EXPECT_TRUE(with(64, 768, 0));
  EXPECT_FALSE(with(65, 768, 0));
  EXPECT_FALSE(with(0, 768, 0));
  EXPECT_FALSE(with(51, 512, 0));
  EXPECT_FALSE(with(51, 769, 0));
  EXPECT_FALSE(with(51, 768, -1));
}

TEST(OfdmTablesDeathTest, RejectInvalidInput) {
  const OfdmConfig invalid{.n_rb = 106, .fft_size = 768, .carrier_hz = 0};
  EXPECT_DEATH(static_cast<void>(make_tx_tables(invalid, -14)), "fatal");
  EXPECT_DEATH(static_cast<void>(make_rx_tables(invalid)), "fatal");
  EXPECT_DEATH(static_cast<void>(make_tx_tables(k20MHz, std::numeric_limits<float>::infinity())),
               "fatal");
  EXPECT_DEATH(static_cast<void>(make_rx_tables(k20MHz, 1.5F)), "fatal");
  EXPECT_DEATH(static_cast<void>(make_rx_tables(k20MHz, -0.5F)), "fatal");
  EXPECT_DEATH(static_cast<void>(phase_compensation(0, 28)), "fatal");
}

}  // namespace
}  // namespace gstack::phy
