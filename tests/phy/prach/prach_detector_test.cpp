// The detector on the reference samples of tests/vectors/uplink/prach.vec and on single slots of
// the transmitter in prach_test_util.h, which the first test compares with them.

#include "phy/uplink/prach_detector.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdint>
#include <numbers>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "tests/common/rt_guard/require.h"
#include "tests/phy/prach/prach_test_util.h"
#include "tests/vectors/io/vector_file.h"

GSTACK_REQUIRE_RT_GUARD();

namespace gstack::phy {
namespace {

using vectors::Case;
using vectors::VectorFile;

constexpr uint8_t kFormats[] = {kPrachFormatA2, kPrachFormatB4};

const VectorFile& reference() {
  static const VectorFile file = VectorFile::open("uplink/prach.vec");
  return file;
}

// The cases that hold samples.
std::vector<const Case*> signals() {
  std::vector<const Case*> found;
  for (const Case& c : reference().cases()) {
    if (c.find("samples") != nullptr) {
      found.push_back(&c);
    }
  }
  return found;
}

// prach-ConfigurationIndex 87 to 109 are A2, 145 to 168 B4: TS 38.211 V17.11.0 Table 6.3.3.2-3.
uint8_t format_of(const Case& c) {
  return c["config_index"].integer() < 110 ? kPrachFormatA2 : kPrachFormatB4;
}

ConfigRequest config_of(const Case& c, uint8_t n_rx) {
  const auto fd_occasion = static_cast<uint8_t>(c["fd_occasion"].integer());
  return make_config({
      .format = format_of(c),
      .n_rb = static_cast<uint16_t>(c["carrier_n_rb"].integer()),
      .n_rx = n_rx,
      .zcz_config = static_cast<uint8_t>(c["zcz_config"].integer()),
      .root_sequence_index = static_cast<uint16_t>(c["root_sequence_index"].integer()),
      .offset_to_carrier = static_cast<uint16_t>(c["offset_to_carrier"].integer()),
      .freq_start_crb =
          static_cast<uint16_t>(c["bwp_start"].integer() + c["freq_start_rb"].integer()),
      .n_fdm = static_cast<uint8_t>(fd_occasion + 1),
  });
}

PrachPdu pdu_of(const Case& c) {
  return {.format = format_of(c),
          .start_symbol = static_cast<uint8_t>(c["start_symbol"].integer()),
          .n_occasions_time = 1,
          .fd_occasion = static_cast<uint8_t>(c["fd_occasion"].integer())};
}

// "3: T_A 5, 7: T_A 0"
std::string list(const PrachDetections& found) {
  std::string text;
  for (const RachEntry& entry : found) {
    text += std::to_string(entry.preamble_index) + ": T_A " + std::to_string(entry.timing_advance) +
            ", ";
  }
  return text;
}

const RachEntry* find(const PrachDetections& found, uint8_t preamble) {
  const auto* const at =
      std::ranges::find(found, preamble, [](const RachEntry& e) { return e.preamble_index; });
  return at == found.end() ? nullptr : at;
}

// T_A counts 260.4 ns and the profile a quarter of that; both are rounded, and noise may decide a
// tie between two steps.
constexpr double kTaTolerance = 0.5 + 0.125 + 0.05;

void expect_only(const PrachDetections& found, uint8_t preamble, double delay_ns) {
  ASSERT_EQ(found.size(), 1) << list(found);
  ASSERT_EQ(found[0].preamble_index, preamble);
  ASSERT_NEAR(found[0].timing_advance, delay_ns / kTaNs, kTaTolerance);
}

// A B4 preamble without delay ends before the last window does: its 12 symbols are 363 + 9216 =
// 9579 samples of 768 per repetition, and the windows cover 12 + 12 * 822 - 27 = 9849. A2 fills its
// symbols.
double missing_db(uint8_t format) {
  return format == kPrachFormatA2 ? 0 : -20 * std::log10(1 - (9'849 - 9'579) / 9'216.0);
}

// --- Reference vectors ------------------------------------------------------------------------

TEST(PrachDetector, TransmitterOfTheTestsMatchesTheReference) {
  ASSERT_EQ(signals().size(), 11);
  for (const Case* const c : signals()) {
    const ConfigRequest config = config_of(*c, 1);
    Slot slot(config);
    const PrachPdu pdu = pdu_of(*c);
    slot.add_preamble({.index = static_cast<uint8_t>((*c)["preamble_index"].integer()),
                       .delay_ns = 0,
                       .amplitude = 1,
                       .offset_hz = 0,
                       .fd_occasion = pdu.fd_occasion,
                       .symbol = pdu.start_symbol},
                      0, std::array{Path{}});
    const std::span<const cf32> expected = (*c)["samples"].array<cf32>();
    const auto start = static_cast<size_t>((*c)["start_sample"].integer());
    const std::span<const cf32> sent = slot.received(0);
    for (size_t i = 0; i < sent.size(); ++i) {
      const bool inside = i >= start && i < start + expected.size();
      // Samples of 139 elements of amplitude 1.
      ASSERT_LT(std::abs(sent[i] - (inside ? expected[i - start] : cf32{})), 1e-3F)
          << c->name() << " sample " << i;
    }
  }
}

// The samples of the reference alone.
TEST(PrachDetector, ReferenceWithoutNoise) {
  constexpr float kAmplitude = 60;
  for (const Case* const c : signals()) {
    for (const uint8_t n_rx : {uint8_t{1}, uint8_t{2}}) {
      const ConfigRequest config = config_of(*c, n_rx);
      Receiver receiver(config);
      const std::span<const cf32> reference = (*c)["samples"].array<cf32>();
      AlignedVector<cs16> samples(slot_samples(config.fft_size));
      const auto start = static_cast<size_t>((*c)["start_sample"].integer());
      std::ranges::transform(reference, samples.begin() + static_cast<ptrdiff_t>(start),
                             [&](cf32 x) {
                               return cs16{static_cast<int16_t>(std::lrint(kAmplitude * x.real())),
                                           static_cast<int16_t>(std::lrint(kAmplitude * x.imag()))};
                             });
      const std::vector<std::span<const cs16>> antennas(n_rx, samples);
      const PrachPdu pdu = pdu_of(*c);
      const PrachDetections& found = receiver.detect(pdu, antennas);
      SCOPED_TRACE(std::string(c->name()));
      ASSERT_NO_FATAL_FAILURE(
          expect_only(found, static_cast<uint8_t>((*c)["preamble_index"].integer()), 0));
      EXPECT_EQ(found[0].timing_advance, 0);
      EXPECT_EQ(found[0].start_symbol, pdu.start_symbol);
      EXPECT_EQ(found[0].fd_occasion, pdu.fd_occasion);
      // 139 elements of amplitude 60 of 32768. A peak half a step beside the steps of the profile
      // is 0.27 dB lower: sinc(0.5 * 139 / 512)^2.
      const double power_dbfs =
          10 * std::log10(139 * std::pow(60 / 32'768.0, 2)) - missing_db(pdu.format);
      EXPECT_LT(found[0].power_dbfs, power_dbfs + 0.02);
      EXPECT_GT(found[0].power_dbfs, power_dbfs - 0.29);
      EXPECT_GT(found[0].snr_db, 5);
    }
  }
}

// The same behind a noise of [104] Table 8.4.2.2-3, 2 antennas in AWGN.
TEST(PrachDetector, ReferenceInNoise) {
  Random random(1);
  constexpr int kTrials = 100;
  for (const Case* const c : signals()) {
    const ConfigRequest config = config_of(*c, 2);
    Receiver receiver(config);
    Slot slot(config);
    const double snr_db = format_of(*c) == kPrachFormatA2 ? -12.0 : -16.5;
    const double amplitude = amplitude_at(snr_db, config.fft_size);
    const std::span<const cf32> reference = (*c)["samples"].array<cf32>();
    const auto start = static_cast<size_t>((*c)["start_sample"].integer());
    int missed = 0;
    int others = 0;
    double snr = 0;
    double power = 0;
    for (int trial = 0; trial < kTrials; ++trial) {
      slot.clear();
      slot.add_samples(reference, start, amplitude);
      slot.add_noise(kNoisePower, random);
      const PrachDetections& found = receiver.detect(pdu_of(*c), slot.samples());
      const RachEntry* const entry =
          find(found, static_cast<uint8_t>((*c)["preamble_index"].integer()));
      missed += entry == nullptr || entry->timing_advance > 1 ? 1 : 0;
      others += static_cast<int>(found.size()) - (entry == nullptr ? 0 : 1);
      if (entry != nullptr) {
        snr += std::pow(10, entry->snr_db / 10) / kTrials;
        power += std::pow(10, entry->power_dbfs / 10) / kTrials;
      }
    }
    EXPECT_EQ(missed, 0) << c->name();  // 1 % is allowed, far less is expected
    EXPECT_LE(others, 1) << c->name();
    // Up to 0.27 dB are lost between two steps of the profile.
    EXPECT_NEAR(10 * std::log10(snr), snr_db - 0.14 - missing_db(format_of(*c)), 0.4) << c->name();
    EXPECT_NEAR(10 * std::log10(power),
                10 * std::log10(139 * amplitude * amplitude) - 20 * std::log10(32'768) - 0.14 -
                    missing_db(format_of(*c)),
                0.4)
        << c->name();
  }
}

// Configuration indices 101 (A2, occasions at symbols 0, 4, 8) and 100, 159, 160: the reference
// says where every occasion of the slot starts. Only the one that was used may report.
TEST(PrachDetector, EveryOccasionOfASlot) {
  Random random(2);
  for (const char* const name :
       {"occasions/101", "occasions/100", "occasions/159", "occasions/160"}) {
    const Case& c = reference()[name];
    const std::span<const uint8_t> symbols = c["symbol"].array<uint8_t>();
    const std::span<const uint16_t> starts = c["start_sample"].array<uint16_t>();
    const uint8_t format =
        std::string_view(name) < "occasions/110" ? kPrachFormatA2 : kPrachFormatB4;
    const ConfigRequest config = make_config({.format = format});
    Receiver receiver(config);
    Slot slot(config);
    const PrachPdu pdu{.format = format,
                       .start_symbol = symbols[0],
                       .n_occasions_time = static_cast<uint8_t>(symbols.size()),
                       .fd_occasion = 0};
    for (size_t used = 0; used < symbols.size(); ++used) {
      // Slot 19 is the second one of the subframe, in which start_sample counts.
      ASSERT_EQ(preamble_timing(format, symbols[used], 768).start + 11'520, starts[used]);
      ASSERT_EQ(preamble_timing(format, symbols[used], 768).prefix,
                c["cp"].array<uint16_t>()[used]);
      slot.clear();
      slot.add_preamble({.index = 13,
                         .delay_ns = 1'000,
                         .amplitude = amplitude_at(0, 768),
                         .symbol = symbols[used]},
                        random);
      slot.add_noise(kNoisePower, random);
      for (size_t occasion = 0; occasion < symbols.size(); ++occasion) {
        const PrachDetections& found = receiver.detect(pdu, slot.samples(), occasion);
        SCOPED_TRACE(std::string(name) + " " + std::to_string(used) + " " +
                     std::to_string(occasion));
        if (occasion == used) {
          ASSERT_NO_FATAL_FAILURE(expect_only(found, 13, 1'000));
          EXPECT_EQ(found[0].start_symbol, symbols[used]);
        } else {
          EXPECT_TRUE(found.empty()) << list(found);
        }
      }
    }
  }
}

// --- Preambles, cyclic shifts, cell radius ----------------------------------------------------

// Every preamble of both formats with every N_CS, at 0 dB: found with its delay, and nothing else.
TEST(PrachDetector, EveryPreambleOfEveryCyclicShiftStep) {
  Random random(3);
  for (const uint8_t format : kFormats) {
    for (uint8_t zcz = 0; zcz < 16; ++zcz) {
      const ConfigRequest config =
          make_config({.format = format,
                       .zcz_config = zcz,
                       .root_sequence_index = static_cast<uint16_t>(8 * zcz)});
      Receiver receiver(config);
      Slot slot(config);
      std::uniform_real_distribution<double> delay(0, receiver.tables().max_delay * kStepNs);
      int others = 0;
      for (uint8_t index = 0; index < kPrachPreambles; ++index) {
        const double delay_ns = delay(random);
        slot.clear();
        slot.add_preamble({.index = index,
                           .delay_ns = delay_ns,
                           .amplitude = amplitude_at(0, 768),
                           .symbol = make_pdu(format).start_symbol},
                          random);
        slot.add_noise(kNoisePower, random);
        const PrachDetections& found = receiver.detect(make_pdu(format), slot.samples());
        const RachEntry* const entry = find(found, index);
        ASSERT_NE(entry, nullptr) << +format << " " << +zcz << " " << +index << " " << delay_ns;
        ASSERT_NEAR(entry->timing_advance, delay_ns / kTaNs, kTaTolerance) << +zcz << " " << +index;
        others += static_cast<int>(found.size()) - 1;
      }
      EXPECT_LE(others, 1) << +format << " " << +zcz;  // 0.1 % of 64 occasions
    }
  }
}

// The preambles of an occasion end at 63: two of the 22 roots * 3 shifts are left over, and other
// cells use other roots.
TEST(PrachDetector, PreamblesOfOtherCellsAreIgnored) {
  Random random(4);
  Receiver receiver(make_config({.root_sequence_index = 0}));
  for (const auto& [root_sequence_index, index] :
       {std::pair{21, 1}, std::pair{21, 2}, std::pair{22, 0}, std::pair{60, 5}}) {
    Slot slot(make_config({.root_sequence_index = static_cast<uint16_t>(root_sequence_index)}));
    for (int trial = 0; trial < 20; ++trial) {
      slot.clear();
      slot.add_preamble({.index = static_cast<uint8_t>(index),
                         .delay_ns = 400.0 * trial,
                         .amplitude = amplitude_at(10, 768),
                         .symbol = 9},
                        random);
      slot.add_noise(kNoisePower, random);
      const PrachDetections& found = receiver.detect(make_pdu(kPrachFormatA2), slot.samples());
      EXPECT_TRUE(found.empty()) << root_sequence_index << ": " << list(found);
    }
  }
}

// Every place in the carrier, the centre of the DFT included, and every DFT size.
TEST(PrachDetector, EveryFrequencyPositionAndFftSize) {
  Random random(5);
  for (const uint16_t fft_size : kOfdmFftSizes) {
    const uint16_t n_rb = fft_size < 1'536 ? 51 : 106;
    for (uint16_t first_rb = 0; first_rb + 12 <= n_rb; ++first_rb) {
      const ConfigRequest config =
          make_config({.n_rb = n_rb, .freq_start_crb = first_rb, .fft_size = fft_size});
      Receiver receiver(config);
      Slot slot(config);
      const auto index = static_cast<uint8_t>(first_rb % 64);
      slot.add_preamble(
          {.index = index, .delay_ns = 2'345, .amplitude = amplitude_at(0, fft_size), .symbol = 9},
          random);
      slot.add_noise(kNoisePower, random);
      SCOPED_TRACE(std::to_string(fft_size) + " " + std::to_string(first_rb));
      ASSERT_NO_FATAL_FAILURE(
          expect_only(receiver.detect(make_pdu(kPrachFormatA2), slot.samples()), index, 2'345));
    }
  }
}

// Frequency occasions side by side: a strong preamble in one of them is invisible in the others.
TEST(PrachDetector, FrequencyOccasionsAreSeparate) {
  Random random(6);
  const ConfigRequest config = make_config({.freq_start_crb = 1, .n_fdm = 4});
  Receiver receiver(config);
  for (uint8_t used = 0; used < 4; ++used) {
    Slot slot(config);
    slot.add_preamble({.index = 20,
                       .delay_ns = 3'000,
                       .amplitude = amplitude_at(30, 768),
                       .fd_occasion = used,
                       .symbol = 9},
                      random);
    slot.add_noise(kNoisePower, random);
    for (uint8_t occasion = 0; occasion < 4; ++occasion) {
      const PrachDetections& found =
          receiver.detect(make_pdu(kPrachFormatA2, occasion), slot.samples());
      if (occasion == used) {
        ASSERT_NO_FATAL_FAILURE(expect_only(found, 20, 3'000));
        EXPECT_EQ(found[0].fd_occasion, occasion);
      } else {
        EXPECT_TRUE(found.empty()) << +used << " " << +occasion << ": " << list(found);
      }
    }
  }
}

// --- Timing and frequency ---------------------------------------------------------------------

// A UE sends up to T_e = 260 ns early, TS 38.133 V17.23.0 Table 7.1.2-1; T_A has no negative
// values. 65 ns are one step: the peak of cyclic shift 0 is the last one of the profile, beside the
// first.
TEST(PrachDetector, EarlyUe) {
  Random random(7);
  for (const uint8_t format : kFormats) {
    const ConfigRequest config = make_config({.format = format});
    Receiver receiver(config);
    Slot slot(config);
    // A slot that begins with the preamble has no sample before it.
    PrachPdu pdu = make_pdu(format);
    pdu.start_symbol = format == kPrachFormatA2 ? 9 : 2;
    for (const double delay_ns : {-260.0, -kStepNs}) {
      for (uint8_t index = 0; index < kPrachPreambles; ++index) {
        slot.clear();
        slot.add_preamble({.index = index,
                           .delay_ns = delay_ns,
                           .amplitude = amplitude_at(0, 768),
                           .symbol = pdu.start_symbol},
                          random);
        slot.add_noise(kNoisePower, random);
        const PrachDetections& found = receiver.detect(pdu, slot.samples());
        ASSERT_EQ(found.size(), 1) << +index << " at " << delay_ns << " ns: " << list(found);
        EXPECT_EQ(found[0].preamble_index, index);
        EXPECT_EQ(found[0].timing_advance, 0);
      }
    }
  }
}

// The strongest path sets T_A, TS 38.104 V17.23.0 8.4.2.1.
TEST(PrachDetector, StrongestPathSetsTheTimingAdvance) {
  Random random(8);
  const ConfigRequest config = make_config({});
  Receiver receiver(config);
  Slot slot(config);
  for (const bool first_is_stronger : {true, false}) {
    slot.clear();
    for (size_t antenna = 0; antenna < 2; ++antenna) {
      const std::array paths{
          Path{.delay_ns = 0, .gain = {first_is_stronger ? cf64{1} : cf64{0.6}}},
          Path{.delay_ns = 2'600, .gain = {first_is_stronger ? cf64{0, 0.6} : cf64{0, 1}}}};
      slot.add_preamble(
          {.index = 7, .delay_ns = 2'000, .amplitude = amplitude_at(0, 768), .symbol = 9}, antenna,
          paths);
    }
    slot.add_noise(kNoisePower, random);
    ASSERT_NO_FATAL_FAILURE(expect_only(receiver.detect(make_pdu(kPrachFormatA2), slot.samples()),
                                        7, first_is_stronger ? 2'000 : 4'600));
  }
}

// --- Several preambles ------------------------------------------------------------------------

struct Pair {
  Preamble first, second;
};

// Two UEs in one occasion, each with a phase of its own on every antenna. Both have to be found in
// every trial, with their delays, and nothing else.
void expect_both(Receiver& receiver, Slot& slot, uint8_t format, Pair pair, double tolerance,
                 Random& random) {
  constexpr int kTrials = 40;
  for (int trial = 0; trial < kTrials; ++trial) {
    slot.clear();
    pair.first.symbol = pair.second.symbol = make_pdu(format).start_symbol;
    slot.add_preamble(pair.first, random);
    slot.add_preamble(pair.second, random);
    slot.add_noise(kNoisePower, random);
    const PrachDetections& found = receiver.detect(make_pdu(format), slot.samples());
    ASSERT_EQ(found.size(), 2) << list(found);
    for (const Preamble& sent : {pair.first, pair.second}) {
      const RachEntry* const entry = find(found, sent.index);
      ASSERT_NE(entry, nullptr) << +sent.index << ": " << list(found);
      ASSERT_NEAR(entry->timing_advance, sent.delay_ns / kTaNs, tolerance) << list(found);
    }
  }
}

// Adjacent cyclic shifts of a root. A later start moves the peak of the second one towards that of
// the first: at the cell edge they are 25 steps apart for A2 and 8, 2.3 elements, for B4.
TEST(PrachDetector, AdjacentCyclicShifts) {
  Random random(9);
  for (const uint8_t format : kFormats) {
    const ConfigRequest config = make_config({.format = format});
    Receiver receiver(config);
    Slot slot(config);
    const double edge = receiver.tables().max_delay * kStepNs;
    for (const auto& [first_ns, second_ns] :
         {std::pair{0.0, 0.0}, std::pair{0.0, edge}, std::pair{edge, 0.0}, std::pair{edge, edge},
          std::pair{1'000.0, 1'100.0}}) {
      for (const double second_db : {0.0, -6.0}) {  // against the first one
        SCOPED_TRACE(std::to_string(format) + " " + std::to_string(first_ns) + " " +
                     std::to_string(second_ns) + " " + std::to_string(second_db));
        ASSERT_NO_FATAL_FAILURE(expect_both(
            receiver, slot, format,
            {{.index = 3, .delay_ns = first_ns, .amplitude = amplitude_at(3, 768)},
             {.index = 4, .delay_ns = second_ns, .amplitude = amplitude_at(3 + second_db, 768)}},
            kTaTolerance + 0.5, random));
      }
    }
  }
}

// The same delay on different roots; the profiles of each contain the other preamble as noise.
TEST(PrachDetector, PreamblesOfDifferentRoots) {
  Random random(10);
  for (const uint8_t format : kFormats) {
    const ConfigRequest config = make_config({.format = format});
    Receiver receiver(config);
    Slot slot(config);
    for (const double second_db : {0.0, -6.0}) {
      SCOPED_TRACE(std::to_string(format) + " " + std::to_string(second_db));
      ASSERT_NO_FATAL_FAILURE(expect_both(
          receiver, slot, format,
          {{.index = 0, .delay_ns = 1'000, .amplitude = amplitude_at(3, 768)},
           {.index = 3, .delay_ns = 1'000, .amplitude = amplitude_at(3 + second_db, 768)}},
          kTaTolerance + 0.5, random));
    }
  }
}

// Cyclic shifts of a root are orthogonal, so a near UE does not hide one that is 12 dB weaker. On
// another root it would: 139 elements put its cross-correlation only 21 dB below its peak.
TEST(PrachDetector, NearAndFarUeOnOneRoot) {
  Random random(11);
  const ConfigRequest config = make_config({});
  Receiver receiver(config);
  Slot slot(config);
  ASSERT_NO_FATAL_FAILURE(
      expect_both(receiver, slot, kPrachFormatA2,
                  {{.index = 6, .delay_ns = 200, .amplitude = amplitude_at(8, 768)},
                   {.index = 7, .delay_ns = 5'000, .amplitude = amplitude_at(-4, 768)}},
                  kTaTolerance + 0.5, random));
}

// Two UEs that chose the same preamble are one entry, with the delay of the stronger one.
TEST(PrachDetector, SamePreambleTwice) {
  Random random(12);
  const ConfigRequest config = make_config({});
  Receiver receiver(config);
  Slot slot(config);
  for (const double second_db : {-3.0, 3.0}) {
    slot.clear();
    slot.add_preamble(
        {.index = 9, .delay_ns = 1'000, .amplitude = amplitude_at(0, 768), .symbol = 9}, random);
    slot.add_preamble(
        {.index = 9, .delay_ns = 5'000, .amplitude = amplitude_at(second_db, 768), .symbol = 9},
        random);
    slot.add_noise(kNoisePower, random);
    ASSERT_NO_FATAL_FAILURE(expect_only(receiver.detect(make_pdu(kPrachFormatA2), slot.samples()),
                                        9, second_db < 0 ? 1'000 : 5'000));
  }
}

TEST(PrachDetector, SixPreamblesAtOnce) {
  Random random(13);
  const ConfigRequest config = make_config({});
  Receiver receiver(config);
  Slot slot(config);
  constexpr std::array<uint8_t, 6> kIndices = {0, 1, 17, 30, 45, 63};
  int others = 0;
  for (int trial = 0; trial < 40; ++trial) {
    slot.clear();
    for (const uint8_t index : kIndices) {
      slot.add_preamble({.index = index,
                         .delay_ns = 150.0 * index,
                         .amplitude = amplitude_at(0, 768),
                         .symbol = 9},
                        random);
    }
    slot.add_noise(kNoisePower, random);
    const PrachDetections& found = receiver.detect(make_pdu(kPrachFormatA2), slot.samples());
    for (const uint8_t index : kIndices) {
      const RachEntry* const entry = find(found, index);
      ASSERT_NE(entry, nullptr) << +index << ": " << list(found);
      ASSERT_NEAR(entry->timing_advance, 150.0 * index / kTaNs, kTaTolerance + 0.5) << +index;
    }
    others += static_cast<int>(found.size() - kIndices.size());
  }
  EXPECT_LE(others, 1);
}

// Nothing but the preamble itself, however strong it is and wherever its peak lies between the
// steps of the profile, with the frequency offset of TS 38.104 V17.23.0 8.4.2.2 on top.
// Cells with 1, 2, 6 and 22 roots.
TEST(PrachDetector, StrongPreambleLeavesNoOthers) {
  Random random(14);
  for (const uint8_t format : kFormats) {
    for (const uint8_t zcz : {uint8_t{1}, uint8_t{2}, uint8_t{6}, uint8_t{14}}) {
      const ConfigRequest config = make_config({.format = format, .zcz_config = zcz});
      Receiver receiver(config);
      Slot slot(config);
      const double edge = receiver.tables().max_delay * kStepNs;
      for (int i = 0; i <= 100; ++i) {
        slot.clear();
        slot.add_preamble({.index = 5,
                           .delay_ns = edge * i / 100,
                           .amplitude = amplitude_at(25, 768),
                           .offset_hz = i % 2 == 0 ? 400.0 : -400.0,
                           .symbol = make_pdu(format).start_symbol},
                          random);
        slot.add_noise(kNoisePower, random);
        SCOPED_TRACE(std::to_string(format) + " " + std::to_string(zcz) + " " + std::to_string(i));
        ASSERT_NO_FATAL_FAILURE(
            expect_only(receiver.detect(make_pdu(format), slot.samples()), 5, edge * i / 100));
      }
    }
  }
}

// --- Other input ------------------------------------------------------------------------------

TEST(PrachDetector, SilenceHoldsNoPreamble) {
  for (const uint8_t format : kFormats) {
    const ConfigRequest config = make_config({.format = format});
    Receiver receiver(config);
    Slot slot(config);
    EXPECT_TRUE(receiver.detect(make_pdu(format), slot.samples()).empty());
  }
}

// The offset of a direct-conversion radio is a line of the spectrum at the carrier centre, here in
// the middle of the preamble band: flat over the delays of every root.
TEST(PrachDetector, DcOffsetIsNoPreamble) {
  Random random(15);
  const ConfigRequest config = make_config({.n_rx = 1, .freq_start_crb = 20});
  Receiver receiver(config);
  Slot slot(config);
  for (int trial = 0; trial < 50; ++trial) {
    slot.clear();
    slot.add_noise(kNoisePower, random);
    const std::vector<cf32> offset(slot_samples(768), cf32{3'000, -2'000});
    slot.add_samples(offset, 0, 1);
    const PrachDetections& found = receiver.detect(make_pdu(kPrachFormatA2), slot.samples());
    EXPECT_TRUE(found.empty()) << list(found);
  }
}

TEST(PrachDetectorDeathTest, WrongArguments) {
  const ConfigRequest config = make_config({});
  const PrachTables tables = make_prach_tables(config);
  PrachDetector detector(config.fft_size, config.n_rx, FftPlanning::Estimated);
  PrachDetections found;
  const AlignedVector<cs16> slot(slot_samples(768));
  const AlignedVector<cs16> half(slot_samples(768) / 2);
  const std::array<std::span<const cs16>, 2> samples{slot, slot};
  const std::array<std::span<const cs16>, 2> cut{slot, half};
  const PrachPdu pdu = make_pdu(kPrachFormatA2);
  EXPECT_DEATH(detector.detect(tables, make_pdu(kPrachFormatB4), 0, samples, found), "is_valid");
  EXPECT_DEATH(detector.detect(tables, pdu, 1, samples, found), "n_occasions_time");
  EXPECT_DEATH(detector.detect(tables, pdu, 0, std::span(samples).first(1), found), "n_rx");
  EXPECT_DEATH(detector.detect(tables, pdu, 0, cut, found), "slot_samples");
  EXPECT_DEATH(PrachDetector(768, 9, FftPlanning::Estimated), "kMaxPrachRx");
}

}  // namespace
}  // namespace gstack::phy
