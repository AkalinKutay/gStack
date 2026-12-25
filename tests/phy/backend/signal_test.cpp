// The signals of these tests against the vectors of tests/reference.

#include "tests/phy/backend/signal.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "tests/phy/backend/air.h"
#include "tests/phy/backend/messages_from_vectors.h"
#include "tests/phy/backend/uplink_signals.h"
#include "tests/vectors/io/vector_file.h"

namespace gstack::phy::backend {
namespace {

using vectors::Case;
using vectors::VectorFile;

TEST(ReferenceSignals, SamplesEqualTheVectors) {
  for (const char* const name : {"ofdm/ofdm_20mhz.vec", "ofdm/ofdm_40mhz.vec"}) {
    SCOPED_TRACE(name);
    const VectorFile file = VectorFile::open(name);
    const Case& c = file["subframe"];
    const Carrier carrier{.n_rb = static_cast<uint16_t>(c["n_rb"].integer()),
                          .fft_size = static_cast<uint16_t>(c["fft_size"].integer()),
                          .center_hz = c["f0_hz"].integer()};
    const std::span<const cf32> re = c["grid"].array<cf32>();
    const std::span<const cf32> expected = c["samples"].array<cf32>();
    ASSERT_EQ(expected.size(), 2 * carrier.slot_samples());
    for (uint32_t slot = 0; slot < 2; ++slot) {
      Grid grid(carrier.n_rb);
      for (size_t i = 0; i < kSymbols * grid.width(); ++i) {
        grid.at(i / grid.width(), i % grid.width()) = cf64(re[slot * kSymbols * grid.width() + i]);
      }
      const std::vector<cf64> samples = modulate(carrier, slot, grid);
      double error = 0;
      for (size_t i = 0; i < samples.size(); ++i) {
        error = std::max(error,
                         std::abs(samples[i] - cf64(expected[slot * carrier.slot_samples() + i])));
      }
      EXPECT_LE(error, 1e-4) << "slot " << slot;  // the vectors have single precision

      std::vector<cs16> rounded(samples.size());
      std::transform(samples.begin(), samples.end(), rounded.begin(), [](cf64 x) {
        return cs16{static_cast<int16_t>(std::lround(100 * x.real())),
                    static_cast<int16_t>(std::lround(100 * x.imag()))};
      });
      const Grid back = demodulate(carrier, slot, rounded);
      double difference = 0;
      for (size_t i = 0; i < kSymbols * grid.width(); ++i) {
        const size_t l = i / grid.width();
        const size_t k = i % grid.width();
        difference = std::max(difference, std::abs(back.at(l, k) / 100.0 - grid.at(l, k)));
      }
      EXPECT_LE(difference, 1e-3) << "slot " << slot;
    }
  }
}

// The PUSCH of uplink/pusch.vec, whose elements the reference has modulated.
TEST(ReferenceSignals, ModulationEqualsTheVectors) {
  const VectorFile file = VectorFile::open("uplink/pusch.vec");
  size_t orders = 0;
  for (const char* const name : {"frc/A3-12", "frc/A4-12", "frc/A5-12", "frc/A9-4"}) {
    SCOPED_TRACE(name);
    const Case& c = file[name];
    const std::span<const uint8_t> owner = c["owner"].array<uint8_t>();
    const std::span<const cf32> re = c["re"].array<cf32>();
    const std::vector<cf64> symbols =
        map_bits(c["scrambled"].unpack_bits(), static_cast<size_t>(c["qam_order"].integer()));
    size_t next = 0;
    size_t next_data = 0;
    double error = 0;
    for (const uint8_t kind : owner) {
      if (kind == 2) {  // UL-SCH
        error = std::max(error, std::abs(symbols.at(next_data++) - cf64(re[next])));
      }
      next += kind != 0 ? 1U : 0U;
    }
    EXPECT_EQ(next_data, symbols.size());
    EXPECT_LE(error, 1e-6);
    ++orders;
  }
  EXPECT_EQ(orders, 4U);
}

// Redundancy version 0 of the file with all versions, element by element: the other versions share
// everything but their bits.
TEST(ReferenceSignals, ReferenceChannelsHaveUnitPower) {
  for (const char* const name : {"A3-12", "A4-12", "A5-12", "A3-13", "A4-13", "A5-13", "A9-4"}) {
    SCOPED_TRACE(name);
    const ReferenceChannel channel(name);
    for (const int64_t slot : {8, 19}) {
      const Grid grid = channel.grid(slot, channel.bits(2));
      for (size_t l = 0; l < kSymbols; ++l) {
        double power = 0;
        for (const cf64 x : grid.symbol(l)) {
          power += std::norm(x);
        }
        EXPECT_NEAR(power / static_cast<double>(grid.width()), 1, 0.06) << "symbol " << l;
      }
    }
    EXPECT_EQ(channel.code_block(0).begin, 0U);
    EXPECT_EQ(channel.code_block(channel.n_code_blocks() - 1).end, channel.bits(0).size());
  }
}

// The SNR of a resource element behind the DFT is the one that Path asks for.
TEST(ReferenceSignals, AirHasTheSnr) {
  constexpr double kSnrDb = 5;
  const ReferenceChannel channel("A3-12");
  const Carrier carrier = carrier_of(channel.cell());
  const std::vector<cf64> sent = modulate(carrier, 8, channel.grid(8, channel.bits(0)));
  const auto mean_power = [&](std::span<const cs16> samples) {
    const Grid grid = demodulate(carrier, 8, samples);
    double power = 0;
    for (size_t l = 0; l < kSymbols; ++l) {
      for (const cf64 x : grid.symbol(l)) {
        power += std::norm(x);
      }
    }
    return power / static_cast<double>(kSymbols * grid.width());
  };
  Air air(carrier, 1, {.snr_db = kSnrDb}, 1), silent(carrier, 1, {.snr_db = kSnrDb}, 1);
  double with_signal = 0;
  double noise = 0;
  for (int64_t slot = 0; slot < 4; ++slot) {
    const auto begin = slot_start_sample(slot, static_cast<uint32_t>(carrier.slot_samples()));
    with_signal += mean_power(air.pass(begin, sent));
    noise += mean_power(silent.pass(begin, {}));
  }
  EXPECT_NEAR(10 * std::log10((with_signal - noise) / noise), kSnrDb, 0.1);
  EXPECT_NEAR(10 * std::log10(noise / 4 / (kReAmplitude * kReAmplitude)), -kSnrDb, 0.1);
}

// The fading channels keep the mean power of the signal.
TEST(ReferenceSignals, FadingKeepsThePower) {
  const ReferenceChannel channel("A3-12");
  const Carrier carrier = carrier_of(channel.cell());
  const std::vector<cf64> sent = modulate(carrier, 8, channel.grid(8, channel.bits(0)));
  const auto power_behind = [&](radio::TdlProfile profile) {
    Air air(carrier, 2, {.profile = profile, .doppler_hz = 100}, 1);
    double power = 0;
    for (int64_t i = 0; i < 200; ++i) {
      // Half a second apart, so that each slot has a fade of its own.
      for (const cs16 x : air.pass(
               slot_start_sample(1'000 * i, static_cast<uint32_t>(carrier.slot_samples())), sent)) {
        power += std::norm(cf64(x.i, x.q));
      }
    }
    return power;
  };
  using radio::TdlProfile;
  const double without = power_behind(TdlProfile::flat);
  for (const TdlProfile profile : {TdlProfile::tdla30, TdlProfile::tdlb100, TdlProfile::tdlc300}) {
    EXPECT_NEAR(10 * std::log10(power_behind(profile) / without), 0, 0.5)
        << "profile " << static_cast<int>(profile);
  }
}

// The three conditions of docs/phy.md 1.3 for the cells that the tests make up.
TEST(ReferenceSignals, CellsAreConsistent) {
  for (const uint32_t center : {640'000U, kTurningCenter}) {
    for (const uint16_t offset : {uint16_t{0}, uint16_t{3}, uint16_t{17}, uint16_t{20}}) {
      for (const uint16_t n_rb : {uint16_t{51}, uint16_t{106}}) {
        const ConfigRequest cell =
            make_cell({.n_rb = n_rb, .offset_to_carrier = offset, .center_arfcn = center});
        const uint32_t distance = cell.ssb_arfcn - 240 - cell.dl_point_a_arfcn;
        EXPECT_GE(distance, 24U * offset);
        EXPECT_LE(distance + 480, 24U * (offset + n_rb));
        EXPECT_EQ(cell.ssb.offset_to_point_a, 2 * (distance / 24));
        EXPECT_EQ(cell.ssb.k_ssb, distance % 24);
        EXPECT_EQ((cell.ssb_arfcn - 600'000) % 96, 0U);
        const uint32_t coreset0 = distance / 24 - offset - 12;  // index 10
        EXPECT_LE(coreset0 + 48, n_rb);
        EXPECT_EQ(cell.ssb.mib >> 7 & 0xF, 10U);
      }
    }
  }
}

}  // namespace
}  // namespace gstack::phy::backend
