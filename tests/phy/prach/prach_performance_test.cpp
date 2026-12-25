// False alarms, missed preambles and timing errors, counted over many occasions with fixed seeds,
// against TS 38.104 V17.23.0 8.4 (phy.md 8.4). The signals come from the transmitter that
// prach_detector_test.cpp compares with the reference samples.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <numbers>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "tests/common/rt_guard/require.h"
#include "tests/common/tsan_scaled.h"
#include "tests/phy/prach/prach_test_util.h"

GSTACK_REQUIRE_RT_GUARD();

namespace gstack::phy {
namespace {

// TS 38.104 V17.23.0 8.4.1.2 and 8.4.2.2.
constexpr double kMaxFalseAlarms = 0.001, kMaxMissed = 0.01;
// What phy.md 8.4 wants to have in hand at every limit of the standard.
constexpr double kReserveDb = 0.5;

struct Tap {
  double delay_ns, power_db;
};
// TS 38.104 V17.23.0 Table G.2.1.1-4.
constexpr Tap kTdlc300[] = {{0, -6.9},   {65, 0},        {70, -7.7},     {190, -2.5},
                            {195, -2.4}, {200, -9.9},    {240, -8.0},    {325, -6.6},
                            {520, -7.1}, {1'045, -13.0}, {1'510, -14.2}, {2'595, -16.0}};

// Rayleigh fading with the classical Doppler spectrum: waves from random directions, each with a
// normal amplitude, so that the gain is exactly normal. Mean power of all paths together: 1.
std::vector<Path> fading_paths(double doppler_hz, size_t fft_size, Random& random) {
  constexpr int kWaves = 12;
  double total = 0;
  for (const Tap& tap : kTdlc300) {
    total += std::pow(10, tap.power_db / 10);
  }
  const double block_s = 1 / kSubcarrierHz;
  const size_t blocks = slot_samples(fft_size) / fft_size;
  std::uniform_real_distribution<double> angle(0, 2 * std::numbers::pi);
  std::vector<Path> paths;
  for (const Tap& tap : kTdlc300) {
    Path path{.delay_ns = tap.delay_ns, .gain = std::vector<cf64>(blocks)};
    const double wave_power = std::pow(10, tap.power_db / 10) / total / kWaves;
    for (int wave = 0; wave < kWaves; ++wave) {
      const cf64 amplitude = complex_normal(random, wave_power);
      const double frequency = doppler_hz * std::cos(angle(random));
      Rotation by_block(0, frequency * block_s);
      for (cf64& gain : path.gain) {
        gain += amplitude * by_block.next();
      }
    }
    paths.push_back(std::move(path));
  }
  return paths;
}

// Delay of the path with the most power over all antennas in the middle of the preamble.
double strongest_delay_ns(const std::vector<std::vector<Path>>& antennas, size_t block) {
  double highest = 0;
  double delay_ns = 0;
  for (size_t tap = 0; tap < std::size(kTdlc300); ++tap) {
    double power = 0;
    for (const std::vector<Path>& paths : antennas) {
      power += std::norm(paths[tap].gain[block]);
    }
    if (power > highest) {
      highest = power;
      delay_ns = kTdlc300[tap].delay_ns;
    }
  }
  return delay_ns;
}

struct Scenario {
  CellOptions cell;
  double snr_db = 0;
  double offset_hz = 0;
  bool fading = false;        // TDLC300-100
  double max_delay_ns = 800;  // in steps of 100 ns, TS 38.141-1 V17.20.0 8.4.1.4.2
  double tolerance_ns = 260;  // TS 38.104 V17.23.0 Table 8.4.2.1-1
  bool pusch = false;         // at 30 dB in all RBs beside the preamble
  uint64_t seed = 1;
};

struct Count {
  int trials = 0, missed = 0, wrong_time = 0, others = 0;
  double largest_error_ns = 0;
  double missed_rate() const { return static_cast<double>(missed) / trials; }
  double others_rate() const { return static_cast<double>(others) / trials; }
};

class Simulation {
 public:
  explicit Simulation(const Scenario& scenario)
      : scenario_(scenario),
        config_(make_config(scenario.cell)),
        pdu_(make_pdu(scenario.cell.format)),
        timing_(preamble_timing(pdu_.format, pdu_.start_symbol, config_.fft_size)),
        receiver_(config_),
        slot_(config_),
        random_(scenario.seed) {}

  // Occasions without a preamble; `others` counts those with a detection.
  Count noise(int trials) {
    Count count{.trials = trials};
    for (int trial = 0; trial < trials; ++trial) {
      slot_.clear();
      add_noise();
      count.others += receiver_.detect(pdu_, slot_.samples()).empty() ? 0 : 1;
    }
    return count;
  }

  // One preamble in every occasion, each of the 64 in turn. Missed: not found, or with a wrong
  // timing. `others` counts the occasions with another preamble in the result.
  Count preambles(int trials) {
    Count count{.trials = trials};
    const auto delays = static_cast<int>(scenario_.max_delay_ns / 100) + 1;
    for (int trial = 0; trial < trials; ++trial) {
      Preamble preamble{.index = static_cast<uint8_t>(trial % 64),
                        .delay_ns = 100.0 * (trial % delays),
                        .amplitude = amplitude_at(scenario_.snr_db, config_.fft_size),
                        .offset_hz = scenario_.offset_hz,
                        .symbol = pdu_.start_symbol};
      slot_.clear();
      double strongest_ns = 0;
      if (scenario_.fading) {
        std::vector<std::vector<Path>> antennas;
        for (size_t antenna = 0; antenna < config_.n_rx; ++antenna) {
          antennas.push_back(fading_paths(100, config_.fft_size, random_));
          slot_.add_preamble(preamble, antenna, antennas.back());
        }
        const size_t middle = timing_.start + timing_.prefix + timing_.useful / 2;
        strongest_ns = strongest_delay_ns(antennas, middle / config_.fft_size);
      } else {
        slot_.add_preamble(preamble, random_);
      }
      add_noise();
      bool found = false;
      bool other = false;
      for (const RachEntry& entry : receiver_.detect(pdu_, slot_.samples())) {
        if (entry.preamble_index != preamble.index) {
          other = true;
          continue;
        }
        const double error =
            std::abs(entry.timing_advance * kTaNs - preamble.delay_ns - strongest_ns);
        count.largest_error_ns = std::max(count.largest_error_ns, error);
        // Half a step of the last place: 0.26 us stands for 260.4 ns.
        found = error <= scenario_.tolerance_ns + 0.5;
        count.wrong_time += found ? 0 : 1;
      }
      count.missed += found ? 0 : 1;
      count.others += other ? 1 : 0;
    }
    return count;
  }

 private:
  void add_noise() {
    slot_.add_noise(kNoisePower, random_, timing_.start, timing_.prefix + timing_.useful);
    if (scenario_.pusch) {
      const double amplitude = amplitude_at(30, config_.fft_size);
      const size_t first = scenario_.cell.freq_start_crb;
      // Two UEs up to 1.1 us early or late: just inside half a prefix, 1.17 us, by which the
      // windows come before the end of the prefix.
      std::uniform_real_distribution<double> offset_ns(-1'100, 1'100);
      slot_.add_pusch(0, first, amplitude, offset_ns(random_), random_);
      slot_.add_pusch(first + 12, scenario_.cell.n_rb - first - 12, amplitude, offset_ns(random_),
                      random_);
    }
  }

  Scenario scenario_;
  ConfigRequest config_;
  PrachPdu pdu_;
  PreambleTiming timing_;
  Receiver receiver_;
  Slot slot_;
  Random random_;
};

void print(const char* what, const Scenario& scenario, const Count& count) {
  std::printf(
      "%-22s %s N_CS %2d %d RX  SNR %6.1f dB: %6d occasions, missed %.4f, timing %d, "
      "others %.5f, largest error %4.0f ns\n",
      what, scenario.cell.format == kPrachFormatA2 ? "A2" : "B4",
      kPrachShiftStep[scenario.cell.zcz_config], scenario.cell.n_rx, scenario.snr_db, count.trials,
      count.missed_rate(), count.wrong_time, count.others_rate(), count.largest_error_ns);
}

// The most events that a limit allows; one is no proof of a higher rate, however few the trials,
// which TSan cuts to a fifth.
int at_most(double rate, int trials) {
  return std::max(1, static_cast<int>(std::floor(rate * trials)));
}

constexpr const auto case_name = [](const auto& info) { return std::string(info.param.name); };

// --- Noise alone ------------------------------------------------------------------------------

struct NoiseCase {
  const char* name;
  uint8_t format, zcz_config, n_rx;
  int trials;
};
void PrintTo(const NoiseCase& c, std::ostream* out) { *out << c.name; }

class PrachFalseAlarm : public testing::TestWithParam<NoiseCase> {};

// The limit holds "for any number of receive antennas", TS 38.104 V17.23.0 8.4.1.1.
TEST_P(PrachFalseAlarm, AtMostOneInAThousand) {
  const NoiseCase& c = GetParam();
  const Scenario scenario{.cell = {.format = c.format, .n_rx = c.n_rx, .zcz_config = c.zcz_config},
                          .seed = 11};
  const Count count = Simulation(scenario).noise(tsan_scaled(c.trials));
  print("noise", scenario, count);
  EXPECT_LE(count.others, at_most(kMaxFalseAlarms, count.trials));
}

// 22 roots, 64 roots, and a single one, whose noise is hardest to estimate.
INSTANTIATE_TEST_SUITE_P(Phy, PrachFalseAlarm,
                         testing::Values(NoiseCase{"A2_Ncs46_1Rx", kPrachFormatA2, 14, 1, 20'000},
                                         NoiseCase{"A2_Ncs46_2Rx", kPrachFormatA2, 14, 2, 20'000},
                                         NoiseCase{"B4_Ncs46_1Rx", kPrachFormatB4, 14, 1, 10'000},
                                         NoiseCase{"B4_Ncs46_2Rx", kPrachFormatB4, 14, 2, 10'000},
                                         NoiseCase{"A2_Ncs0_1Rx", kPrachFormatA2, 0, 1, 10'000},
                                         NoiseCase{"A2_Ncs2_1Rx", kPrachFormatA2, 1, 1, 10'000},
                                         NoiseCase{"A2_Ncs2_2Rx", kPrachFormatA2, 1, 2, 10'000},
                                         NoiseCase{"A2_Ncs13_4Rx", kPrachFormatA2, 7, 4, 10'000}),
                         case_name);

// --- One preamble -----------------------------------------------------------------------------

struct Requirement {
  const char* name;
  uint8_t format;
  bool fading;
  double snr_db;
};
void PrintTo(const Requirement& r, std::ostream* out) { *out << r.name; }

class PrachDetection : public testing::TestWithParam<Requirement> {};

// TS 38.104 V17.23.0 Table 8.4.2.2-3, two antennas, with the timing offsets of TS 38.141-1.
TEST_P(PrachDetection, MeetsTheRequirement) {
  const Requirement& r = GetParam();
  const Scenario scenario{.cell = {.format = r.format},
                          .snr_db = r.snr_db - kReserveDb,
                          .offset_hz = r.fading ? 400.0 : 0.0,
                          .fading = r.fading,
                          .tolerance_ns = r.fading ? 1'770.0 : 260.0,
                          .seed = 12};
  const Count count = Simulation(scenario).preambles(tsan_scaled(4'000));
  print(r.fading ? "TDLC300-100, 400 Hz" : "AWGN", scenario, count);
  EXPECT_LE(count.missed_rate(), kMaxMissed);
  EXPECT_LE(count.others, at_most(kMaxFalseAlarms, count.trials));
}

INSTANTIATE_TEST_SUITE_P(Phy, PrachDetection,
                         testing::Values(Requirement{"A2_Awgn", kPrachFormatA2, false, -12.0},
                                         Requirement{"B4_Awgn", kPrachFormatB4, false, -16.5},
                                         Requirement{"A2_Tdlc300", kPrachFormatA2, true, -5.7},
                                         Requirement{"B4_Tdlc300", kPrachFormatB4, true, -9.9}),
                         case_name);

class PrachFormatTest : public testing::TestWithParam<uint8_t> {
 protected:
  // TS 38.104 V17.23.0 Table 8.4.2.2-3, two antennas, AWGN, less the reserve.
  double snr_db() const { return (GetParam() == kPrachFormatA2 ? -12.0 : -16.5) - kReserveDb; }
};
constexpr const auto format_name = [](const auto& info) {
  return std::string(info.param == kPrachFormatA2 ? "A2" : "B4");
};
INSTANTIATE_TEST_SUITE_P(Phy, PrachFormatTest, testing::Values(kPrachFormatA2, kPrachFormatB4),
                         format_name);

// The delays of the whole cell instead of the first 0.8 us.
TEST_P(PrachFormatTest, UpToTheCellEdge) {
  const CellOptions cell{.format = GetParam()};
  const Scenario scenario{.cell = cell,
                          .snr_db = snr_db(),
                          .max_delay_ns = make_prach_tables(make_config(cell)).max_delay * kStepNs,
                          .seed = 13};
  const Count count = Simulation(scenario).preambles(tsan_scaled(4'000));
  print("AWGN, whole cell", scenario, count);
  EXPECT_LE(count.missed_rate(), kMaxMissed);
  EXPECT_LE(count.others, at_most(kMaxFalseAlarms, count.trials));
}

// The standard has no limit for one antenna. The energy of two of them, 3 dB more, reaches it with
// less noise beside it.
TEST_P(PrachFormatTest, OneAntennaWithTheEnergyOfTwo) {
  const Scenario scenario{
      .cell = {.format = GetParam(), .n_rx = 1}, .snr_db = snr_db() + 3, .seed = 14};
  const Count count = Simulation(scenario).preambles(tsan_scaled(4'000));
  print("AWGN", scenario, count);
  EXPECT_LE(count.missed_rate(), kMaxMissed);
  EXPECT_LE(count.others, at_most(kMaxFalseAlarms, count.trials));
}

// PUSCH on both sides of the band, 42 to 47 dB above the preamble in each subcarrier. It must
// neither look like a preamble nor hide one at the limit of the standard.
TEST_P(PrachFormatTest, BesideStrongPusch) {
  const Scenario scenario{
      .cell = {.format = GetParam()}, .snr_db = snr_db(), .pusch = true, .seed = 15};
  const Count noise = Simulation(scenario).noise(tsan_scaled(4'000));
  print("PUSCH, no preamble", scenario, noise);
  EXPECT_LE(noise.others, at_most(kMaxFalseAlarms, noise.trials));
  const Count count = Simulation(scenario).preambles(tsan_scaled(3'000));
  print("PUSCH", scenario, count);
  EXPECT_LE(count.missed_rate(), kMaxMissed);
  EXPECT_LE(count.others, at_most(kMaxFalseAlarms, count.trials));
}

// A frequency offset f turns the phase from repetition to repetition; the sum over the time T of
// the preamble loses 20 log10(sinc(f T)). Nothing else may get lost: with that much more SNR the
// requirement holds. 380 Hz is what TS 38.101-1 V17.23.0 6.4.1 allows a UE (phy.md 3.6).
TEST_P(PrachFormatTest, FrequencyOffset) {
  const double duration_s = (GetParam() == kPrachFormatA2 ? 4 : 12) / kSubcarrierHz;
  for (const double offset_hz : {-1'000.0, -380.0, 380.0, 1'000.0}) {
    const double turns = std::numbers::pi * offset_hz * duration_s;
    const Scenario scenario{.cell = {.format = GetParam()},
                            .snr_db = snr_db() - 20 * std::log10(std::sin(turns) / turns),
                            .offset_hz = offset_hz,
                            .seed = 16};
    const Count count = Simulation(scenario).preambles(tsan_scaled(1'500));
    print(("offset " + std::to_string(std::lround(offset_hz)) + " Hz").c_str(), scenario, count);
    EXPECT_LE(count.missed_rate(), kMaxMissed) << offset_hz;
    EXPECT_LE(count.others, at_most(2 * kMaxFalseAlarms, count.trials)) << offset_hz;
  }
}

}  // namespace
}  // namespace gstack::phy
