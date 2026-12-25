#pragma once

// Many PUCCHs through fading channels, noise and the receiver, and what became of their bits.

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <numbers>
#include <random>
#include <span>
#include <utility>
#include <vector>

#include "common/rt/guard.h"
#include "common/types.h"
#include "phy/api/messages.h"
#include "phy/common/resource_grid.h"
#include "phy/uplink/pucch_receiver.h"
#include "tests/phy/pucch/pucch_signals.h"

namespace gstack::phy::test {

using cf64 = std::complex<double>;

inline constexpr double kSubcarrierHz = 30e3;
// Useful part and cyclic prefix, (2048 + 144) kappa T_c / 2: TS 38.211 V17.11.0 5.3.1.
inline constexpr double kSymbolSeconds = 2192.0 / (30e3 * 2048);

struct Tap {
  double delay_ns, power_db;
};
inline constexpr std::array<Tap, 1> kFlat = {{{0, 0}}};
// TS 38.104 V17.23.0 Tables G.2.1.1-2 and G.2.1.1-4.
inline constexpr std::array<Tap, 12> kTdlA30 = {{{0, -15.5},
                                                 {10, 0},
                                                 {15, -5.1},
                                                 {20, -5.1},
                                                 {25, -9.6},
                                                 {50, -8.2},
                                                 {65, -13.1},
                                                 {75, -11.5},
                                                 {105, -11.0},
                                                 {135, -16.2},
                                                 {150, -16.6},
                                                 {290, -26.2}}};
inline constexpr std::array<Tap, 12> kTdlC300 = {{{0, -6.9},
                                                  {65, 0},
                                                  {70, -7.7},
                                                  {190, -2.5},
                                                  {195, -2.4},
                                                  {200, -9.9},
                                                  {240, -8.0},
                                                  {325, -6.6},
                                                  {520, -7.1},
                                                  {1045, -13.0},
                                                  {1510, -14.2},
                                                  {2595, -16.0}}};

// One UE and its way to the receiver.
struct User {
  PucchPdu pdu{};
  double snr_db = 0;  // per resource element and antenna, TS 38.104 V17.23.0 8.1.1
  double delay_ns = 0;
  double cfo_hz = 0;
  bool silent = false;       // asked for a PUCCH, but it did not hear that
  bool negative_sr = false;  // formats 0 and 1: no SR in spite of sr_bits = 1
  int fixed_harq = -1;       // 0 or 1: all HARQ-ACK bits
};

struct Scenario {
  std::vector<User> users;
  std::span<const Tap> taps = kTdlC300;
  double doppler_hz = 100;  // 0 with one tap: constant amplitude and random phase
  size_t n_rx = 2;
  size_t n_rb = 51;
  uint16_t offset_to_carrier = 0;
  uint8_t slot = 8;
};

// What happened to the bits of one user. DTX of the receiver counts as NACK and as negative SR.
struct Tally {
  int sent = 0, silent = 0;
  int ack_bits = 0, missed_acks = 0;    // sent as ACK, not received as such
  int nack_bits = 0, nack_to_ack = 0;   // sent as NACK, received as ACK
  int silent_bits = 0, dtx_to_ack = 0;  // HARQ-ACK bits of a silent user, received as ACK
  int silent_present = 0;               // detection = Present for a silent user
  int blocks_lost = 0;                  // Dtx, wrong CRC or any wrong bit
  int undetected = 0;                   // Present with a valid CRC or none, and a wrong bit
  int sent_dtx = 0;
  int sr_missed = 0, sr_false = 0;  // of those that sent something
  int sr_positive = 0, sr_negative = 0;
  double sinr_sum = 0, timing_sum = 0, timing_square = 0;

  static double rate(int count, int of) { return of == 0 ? 0 : static_cast<double>(count) / of; }
  double missed_ack_rate() const { return rate(missed_acks, ack_bits); }
  double nack_to_ack_rate() const { return rate(nack_to_ack, nack_bits); }
  double dtx_to_ack_rate() const { return rate(dtx_to_ack, silent_bits); }
  double present_rate() const { return rate(silent_present, silent); }
  double bler() const { return rate(blocks_lost, sent); }
};

inline cf64 complex_normal(std::mt19937_64& random, double power) {
  std::normal_distribution<double> normal(0, std::sqrt(power / 2));
  const double re = normal(random);
  return {re, normal(random)};
}

// Adds what one antenna receives of a transmission. Every path is a sum of waves from random
// directions with normal amplitudes: Rayleigh fading with the classical Doppler spectrum.
inline void add_received(std::span<const SymbolElements> sent, std::span<const Tap> taps,
                         double doppler_hz, const User& user, size_t offset_to_carrier,
                         size_t antenna, std::mt19937_64& random, ResourceGrid& grid) {
  constexpr size_t kWaves = 8;
  const bool fading = taps.size() > 1 || doppler_hz > 0;
  std::uniform_real_distribution<double> angle(0, 2 * std::numbers::pi);
  double total = 0;
  for (const Tap& tap : taps) {
    total += std::pow(10, tap.power_db / 10);
  }
  std::vector<std::vector<cf64>> h(sent.size());
  for (size_t i = 0; i < sent.size(); ++i) {
    h[i].resize(sent[i].values.size());
  }
  for (const Tap& tap : taps) {
    const double power = std::pow(10, tap.power_db / 10) / total;
    std::array<cf64, kWaves> wave{};
    std::array<double, kWaves> turn{};  // per symbol
    for (size_t w = 0; w < (fading ? kWaves : 1); ++w) {
      wave[w] = fading ? complex_normal(random, power / kWaves) : std::polar(1.0, angle(random));
      const double doppler = fading ? doppler_hz * std::cos(angle(random)) : 0;
      turn[w] = 2 * std::numbers::pi * kSymbolSeconds * (doppler + user.cfo_hz);
    }
    const double per_subcarrier =
        -2 * std::numbers::pi * kSubcarrierHz * (tap.delay_ns + user.delay_ns) * 1e-9;
    const cf64 step = std::polar(1.0, per_subcarrier);
    for (size_t i = 0; i < sent.size(); ++i) {
      cf64 gain{};
      for (size_t w = 0; w < kWaves; ++w) {
        gain += wave[w] * std::polar(1.0, turn[w] * static_cast<double>(sent[i].symbol));
      }
      const size_t first = (sent[i].first_crb - offset_to_carrier) * kSubcarriersPerRb;
      gain *= std::polar(1.0, per_subcarrier * static_cast<double>(first));
      for (cf64& value : h[i]) {
        value += gain;
        gain *= step;
      }
    }
  }
  const double amplitude = std::pow(10, user.snr_db / 20);
  for (size_t i = 0; i < sent.size(); ++i) {
    const std::span<cf32> to =
        grid.symbol(antenna, sent[i].symbol)
            .subspan((sent[i].first_crb - offset_to_carrier) * kSubcarriersPerRb);
    for (size_t k = 0; k < sent[i].values.size(); ++k) {
      to[k] += cf32(amplitude * h[i][k] * cf64(sent[i].values[k]));
    }
  }
}

inline Uci random_uci(const User& user, std::mt19937_64& random) {
  const PucchPdu& pdu = user.pdu;
  const auto bits = [&](size_t n) {
    std::vector<uint8_t> list(n);
    std::generate(list.begin(), list.end(), [&] { return static_cast<uint8_t>(random() >> 63); });
    return list;
  };
  Uci uci;
  uci.harq = bits(pdu.harq_bits);
  if (user.fixed_harq >= 0) {
    std::fill(uci.harq.begin(), uci.harq.end(), static_cast<uint8_t>(user.fixed_harq));
  }
  if (pdu.format == 2) {
    uci.sr = bits(pdu.sr_bits);
    uci.csi1 = bits(pdu.csi1_bits);
  } else {
    uci.positive_sr = pdu.sr_bits != 0 && !user.negative_sr;
  }
  return uci;
}

inline PucchReceiver& shared_receiver() {
  static const auto receiver = std::make_unique<PucchReceiver>();
  return *receiver;
}

inline void count(const User& user, const Uci& uci, const UciEntry& entry, Tally& tally) {
  const bool present = (user.pdu.harq_bits != 0 ? entry.harq
                        : user.pdu.sr_bits != 0 ? entry.sr
                                                : entry.csi1)
                           .detection.state == DetState::Present;
  const CrcStatus crc = (user.pdu.harq_bits != 0 ? entry.harq : entry.csi1).crc;
  const bool usable = present && crc != CrcStatus::Fail;
  const std::vector<uint8_t> harq = payload_bits(entry, entry.harq);
  if (user.silent) {
    ++tally.silent;
    tally.silent_present += present ? 1 : 0;
    tally.silent_bits += static_cast<int>(harq.size());
    for (const uint8_t bit : harq) {
      tally.dtx_to_ack += usable && bit != 0 ? 1 : 0;
    }
    return;
  }
  ++tally.sent;
  tally.sent_dtx += present ? 0 : 1;
  bool wrong = false;
  for (size_t i = 0; i < harq.size(); ++i) {
    const bool received = usable && harq[i] != 0;
    if (uci.harq[i] != 0) {
      ++tally.ack_bits;
      tally.missed_acks += received ? 0 : 1;
    } else {
      ++tally.nack_bits;
      tally.nack_to_ack += received ? 1 : 0;
    }
    wrong = wrong || harq[i] != uci.harq[i];
  }
  if (user.pdu.format == 2) {
    wrong = wrong || payload_bits(entry, entry.sr) != uci.sr ||
            payload_bits(entry, entry.csi1) != uci.csi1;
  } else if (user.pdu.sr_bits != 0) {
    const bool positive = usable && payload_bits(entry, entry.sr).at(0) != 0;
    if (uci.positive_sr) {
      ++tally.sr_positive;
      tally.sr_missed += positive ? 0 : 1;
    } else {
      ++tally.sr_negative;
      tally.sr_false += positive ? 1 : 0;
    }
    wrong = wrong || positive != uci.positive_sr;
  }
  tally.blocks_lost += usable && !wrong ? 0 : 1;
  tally.undetected += usable && wrong ? 1 : 0;
  if (present) {
    tally.sinr_sum += static_cast<double>(entry.sinr_db);
    tally.timing_sum += entry.timing_offset_ns;
    tally.timing_square += static_cast<double>(entry.timing_offset_ns) * entry.timing_offset_ns;
  }
}

// One tally for each user.
inline std::vector<Tally> simulate(const Scenario& scenario, int trials, uint64_t seed) {
  std::mt19937_64 random(seed);
  ResourceGrid grid(scenario.n_rx, scenario.n_rb);
  std::vector<PucchPdu> pdus;
  for (const User& user : scenario.users) {
    pdus.push_back(user.pdu);
  }
  // The resource blocks that the receiver looks at, each once.
  std::vector<std::pair<size_t, size_t>> blocks;
  for (const PucchPdu& pdu : pdus) {
    for (size_t l = 0; l < pdu.n_symbols; ++l) {
      for (size_t rb = 0; rb < pdu.n_rb; ++rb) {
        blocks.emplace_back(pdu.start_symbol + l,
                            first_crb_of(pdu, l) - scenario.offset_to_carrier + rb);
      }
    }
  }
  std::sort(blocks.begin(), blocks.end());
  blocks.erase(std::unique(blocks.begin(), blocks.end()), blocks.end());

  PucchReceiver& receiver = shared_receiver();
  std::vector<Tally> tallies(pdus.size());
  std::vector<Uci> uci(pdus.size());
  std::normal_distribution<float> noise(0, std::numbers::sqrt2_v<float> / 2);
  for (int trial = 0; trial < trials; ++trial) {
    for (size_t a = 0; a < scenario.n_rx; ++a) {
      for (const auto& [l, rb] : blocks) {
        for (cf32& value : grid.symbol(a, l).subspan(rb * kSubcarriersPerRb, kSubcarriersPerRb)) {
          const float re = noise(random);
          value = {re, noise(random)};
        }
      }
    }
    for (size_t u = 0; u < pdus.size(); ++u) {
      const User& user = scenario.users[u];
      uci[u] = random_uci(user, random);
      const bool nothing = pdus[u].format < 2 && pdus[u].harq_bits == 0 && !uci[u].positive_sr;
      if (user.silent || nothing) {
        continue;
      }
      const std::vector<SymbolElements> sent = transmit(pdus[u], scenario.slot, uci[u]);
      for (size_t a = 0; a < scenario.n_rx; ++a) {
        add_received(sent, scenario.taps, scenario.doppler_hz, user, scenario.offset_to_carrier, a,
                     random, grid);
      }
    }
    std::array<UciEntry, kMaxPucch> entries{};
    {
      const rt::RtScope scope;
      receiver.start(grid, scenario.offset_to_carrier, {0, 0, scenario.slot}, pdus);
      for (size_t u = 0; u < pdus.size(); ++u) {
        entries[u] = receiver.receive(u);
      }
    }
    for (size_t u = 0; u < pdus.size(); ++u) {
      count(scenario.users[u], uci[u], entries[u], tallies[u]);
    }
  }
  return tallies;
}

// --- The transmissions of TS 38.104 V17.23.0 8.3 -------------------------------------------------

// Table 8.3.2.1-1.
inline PucchPdu format0_pdu(uint8_t n_symbols, uint16_t harq_bits, uint8_t sr_bits = 0,
                            uint16_t n_rb = 51) {
  PucchPdu pdu{};
  pdu.rnti = 0x4601;
  pdu.format = 0;
  pdu.bwp_size = n_rb;
  pdu.n_rb = 1;
  pdu.start_symbol = static_cast<uint8_t>(14 - n_symbols);
  pdu.n_symbols = n_symbols;
  pdu.freq_hopping = n_symbols == 2;
  pdu.second_hop_prb = static_cast<uint16_t>(n_rb - 1);
  pdu.harq_bits = harq_bits;
  pdu.sr_bits = sr_bits;
  return pdu;
}

// Table 8.3.3.1.1-1.
inline PucchPdu format1_pdu(uint16_t harq_bits, uint8_t n_symbols = 14, bool hopping = true,
                            uint16_t n_rb = 51) {
  PucchPdu pdu = format0_pdu(1, harq_bits, harq_bits == 0 ? 1 : 0, n_rb);
  pdu.format = 1;
  pdu.start_symbol = 0;
  pdu.n_symbols = n_symbols;
  pdu.freq_hopping = hopping;
  return pdu;
}

// Tables 8.3.4.1.1-1 (1 symbol, 4 bits, 4 PRB) and 8.3.4.2.1-1 (2 symbols, 22 bits, 9 PRB).
inline PucchPdu format2_pdu(uint16_t n_pucch_rb, uint8_t n_symbols, uint16_t harq_bits,
                            uint16_t csi1_bits = 0, bool hopping = true, uint16_t n_rb = 51) {
  PucchPdu pdu{};
  pdu.rnti = 0x4601;
  pdu.format = 2;
  pdu.bwp_size = n_rb;
  pdu.n_rb = n_pucch_rb;
  pdu.start_symbol = static_cast<uint8_t>(14 - n_symbols);
  pdu.n_symbols = n_symbols;
  pdu.freq_hopping = hopping && n_symbols == 2;
  pdu.second_hop_prb = static_cast<uint16_t>(n_rb - n_pucch_rb);
  pdu.harq_bits = harq_bits;
  pdu.csi1_bits = csi1_bits;
  return pdu;
}

}  // namespace gstack::phy::test
