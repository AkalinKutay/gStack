#pragma once

// A UE and L1 with a fading channel between them: HARQ transmissions of TS 38.104 V17.23.0 8.2.1.
// The channel works on the grid, in double precision, and goes on in time from one transmission to
// the next, so that a retransmission meets the fading that the Doppler frequency gives it.

#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <random>
#include <span>
#include <utility>
#include <vector>

#include "common/types.h"
#include "phy/api/messages.h"
#include "phy/common/resource_grid.h"
#include "tests/phy/channel_estimator/uplink_channel.h"
#include "tests/phy/pusch/pusch_chain.h"
#include "tests/phy/pusch/pusch_transmitter.h"

namespace gstack::phy::test {

// One receive antenna: tapped delay line with the spectrum of Clarke's model, sixteen waves a path
// from directions that are drawn once. Without paths: a single one of constant power.
class FadingAntenna {
 public:
  FadingAntenna(const ChannelSpec& spec, size_t n_subcarriers, std::mt19937_64& random)
      : spec_(spec), n_subcarriers_(n_subcarriers) {
    std::uniform_real_distribution<double> angle(0, 2 * kPi);
    if (spec.paths.empty()) {
      Tap tap{};
      tap.amplitude = 1;
      tap.n_waves = 1;
      tap.phase[0] = angle(random);
      taps_.push_back(tap);
      return;
    }
    double total = 0;
    for (const Path& path : spec.paths) {
      total += std::pow(10, path.power_db / 10);
    }
    for (const Path& path : spec.paths) {
      Tap tap{};
      tap.delay_ns = path.delay_ns;
      tap.n_waves = kWaves;
      tap.amplitude = std::sqrt(std::pow(10, path.power_db / 10) / total / kWaves);
      const double direction = angle(random) / kWaves;
      for (size_t w = 0; w < kWaves; ++w) {
        tap.phase[w] = angle(random);
        tap.turn[w] = 2 * kPi * spec.doppler_hz *
                      std::cos(direction + 2 * kPi * static_cast<double>(w) / kWaves);
      }
      taps_.push_back(tap);
    }
  }

  // Of the slot that begins at the time start.
  Response at(double start) const {
    std::vector<cf64> h(kSymbolsPerSlot * n_subcarriers_);
    for (const Tap& tap : taps_) {
      const cf64 step =
          std::polar(1.0, -2 * kPi * kSubcarrierHz * (tap.delay_ns + spec_.delay_ns) * 1e-9);
      for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
        const double time = start + static_cast<double>(l) * kSymbolSeconds;
        cf64 gain{};
        for (size_t w = 0; w < tap.n_waves; ++w) {
          gain += std::polar(tap.amplitude, tap.phase[w] + tap.turn[w] * time);
        }
        gain *= std::polar(1.0, 2 * kPi * spec_.cfo_hz * static_cast<double>(l) * kSymbolSeconds);
        for (size_t k = 0; k < n_subcarriers_; ++k) {
          h[l * n_subcarriers_ + k] += gain;
          gain *= step;
        }
      }
    }
    return {n_subcarriers_, std::move(h)};
  }

 private:
  static constexpr size_t kWaves = 16;
  struct Tap {
    double delay_ns, amplitude;
    size_t n_waves;
    std::array<double, kWaves> phase, turn;
  };
  ChannelSpec spec_;
  size_t n_subcarriers_;
  std::vector<Tap> taps_;
};

struct LinkResult {
  int slots = 0, tbs_right = 0;    // throughput: tbs_right / slots of the maximum
  int first = 0, first_wrong = 0;  // BLER of the first transmissions
  int dtx = 0;                     // PUSCHs that L1 took for nothing
  int undetected = 0;              // the CRC is right, the TB is not
  double throughput() const { return tbs_right / static_cast<double>(slots); }
  double first_bler() const { return first_wrong / static_cast<double>(first); }
};

// One HARQ process with a PUSCH every 5 ms, which is an UL slot of 7D1S2U, at most four
// transmissions of a TB with RV 0, 2, 3, 1. snr_db: per receive antenna.
inline LinkResult run_link(PuschChain& chain, const PuschCell& cell, PuschPdu pdu,
                           const ChannelSpec& channel, size_t n_rx, double snr_db, int n_slots,
                           uint64_t seed) {
  constexpr std::array<uint8_t, 4> kRv = {0, 2, 3, 1};
  constexpr double kPeriod = 5e-3;
  std::mt19937_64 random(seed);
  std::vector<FadingAntenna> antennas;
  for (size_t a = 0; a < n_rx; ++a) {
    antennas.emplace_back(channel, size_t{12} * cell.carrier_n_rb, random);
  }
  ResourceGrid received(n_rx, cell.carrier_n_rb);
  LinkResult result;
  std::vector<uint8_t> tb;
  size_t transmission = 0;
  for (int slot = 0; slot < n_slots; ++slot) {
    if (transmission == 0) {
      tb = random_tb(random, pdu);
    }
    pdu.rv = kRv.at(transmission);
    const SentPusch sent = transmit(cell, 8, pdu, tb, random_uci(random, pdu.uci));
    std::vector<Response> responses;
    responses.reserve(n_rx);
    for (const FadingAntenna& antenna : antennas) {
      responses.push_back(antenna.at(slot * kPeriod));
    }
    receive(sent.grid, responses, std::pow(10, -snr_db / 10), random, received);
    pdu.new_data = transmission == 0;
    const Received r = chain.receive(cell, 8, pdu, received);
    GSTACK_ASSERT(r.valid);
    const bool right = r.crc.tb_ok && r.tb == tb;
    result.undetected += r.crc.tb_ok && !right ? 1 : 0;
    ++result.slots;
    result.tbs_right += right ? 1 : 0;
    result.dtx += r.crc.pusch.state == DetState::Dtx ? 1 : 0;
    if (transmission == 0) {
      ++result.first;
      result.first_wrong += right ? 0 : 1;
    }
    transmission = right || transmission == 3 ? 0 : transmission + 1;
  }
  chain.harq().release_all();
  return result;
}

struct SingleResult {
  int slots = 0, lost = 0, dtx = 0;
  int undetected = 0;  // the CRC is right, the TB is not
  double bler() const { return lost / static_cast<double>(slots); }
};

// Single transmissions, each through a channel of its own. The same seed gives the same TBs,
// channels and noise.
inline SingleResult run_single(PuschChain& chain, const PuschCell& cell, const PuschPdu& pdu,
                               const ChannelSpec& channel, size_t n_rx, double snr_db, int n_slots,
                               uint64_t seed) {
  std::mt19937_64 random(seed);
  SingleResult result;
  ResourceGrid received(n_rx, cell.carrier_n_rb);
  for (int slot = 0; slot < n_slots; ++slot) {
    const std::vector<uint8_t> tb = random_tb(random, pdu);
    const SentPusch sent = transmit(cell, 8, pdu, tb, random_uci(random, pdu.uci));
    std::vector<Response> responses;
    for (size_t a = 0; a < n_rx; ++a) {
      responses.emplace_back(channel, sent.grid.n_subcarriers(), random);
    }
    receive(sent.grid, responses, std::pow(10, -snr_db / 10), random, received);
    const Received r = chain.receive(cell, 8, pdu, received);
    GSTACK_ASSERT(r.valid);
    const bool right = r.crc.tb_ok && r.tb == tb;
    ++result.slots;
    result.lost += right ? 0 : 1;
    result.undetected += r.crc.tb_ok && !right ? 1 : 0;
    result.dtx += r.crc.pusch.state == DetState::Dtx ? 1 : 0;
    chain.harq().release_all();
  }
  return result;
}

}  // namespace gstack::phy::test
