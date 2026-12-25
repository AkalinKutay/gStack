#pragma once

// What the channel estimate costs: the SNR by which a receiver that knows the channel may be worse
// off and still get as much information out of the LLRs as one that has to estimate it. Both see
// the same slots with the same noise, so that few of them are enough.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <random>
#include <span>
#include <vector>

#include "common/types.h"
#include "phy/common/llr.h"
#include "phy/common/resource_grid.h"
#include "phy/modulation/demapper.h"
#include "phy/modulation/mapper.h"
#include "phy/uplink/channel_estimator.h"
#include "phy/uplink/equalizer.h"
#include "tests/phy/channel_estimator/signals.h"
#include "tests/phy/channel_estimator/uplink_channel.h"

namespace gstack::phy::test {

// Makes the responses of the antennas for one slot.
using ChannelSource = std::function<std::vector<Response>(size_t n_antennas, size_t n_subcarriers,
                                                          std::mt19937_64& random)>;

// Mutual information of bits and LLRs, 1 - E log2(1 + e^(-s L)) with L > 0 for a right decision.
// A decoder does not mind the scale of the LLRs of a transport block, so every slot gets the best
// s.
class Information {
 public:
  void add(std::span<const int8_t> llr, const uint8_t* bits, size_t first_bit) {
    for (size_t i = 0; i < llr.size(); ++i) {
      const size_t at = first_bit + i;
      const bool one = (bits[at / 8] >> (7 - at % 8) & 1) != 0;
      const double right = (one ? -1.0 : 1.0) * llr[i] / static_cast<double>(kLlrScale);
      for (size_t s = 0; s < kScales.size(); ++s) {
        slot_[s] += std::log2(1 + std::exp(-kScales[s] * right));
      }
    }
    n_bits_ += static_cast<double>(llr.size());
  }
  void end_slot() {
    missing_ += *std::min_element(slot_.begin(), slot_.end());
    slot_.fill(0);
  }
  double per_bit() const { return 1 - missing_ / n_bits_; }

 private:
  static constexpr std::array<double, 7> kScales = {0.35, 0.5, 0.7, 0.85, 1, 1.25, 1.6};
  std::array<double, kScales.size()> slot_{};
  double missing_ = 0, n_bits_ = 0;
};

struct Loss {
  double db, information;  // the latter with the known channel
};

inline Loss measure_loss(ChannelEstimator& estimator, const UplinkSignal& signal, uint8_t qam_order,
                         double snr_db, size_t n_antennas, const ChannelSource& source, int n_slots,
                         uint64_t seed) {
  constexpr double kStepDb = 0.5;
  std::mt19937_64 random(seed);
  const size_t n_rb = grid_rbs(signal);
  ResourceGrid sent(1, n_rb);
  ResourceGrid received(n_antennas, n_rb);
  ChannelEstimate estimate(n_antennas, n_rb);
  const size_t n_subcarriers = sent.n_subcarriers();
  std::vector<uint8_t> bits(kSymbolsPerSlot * n_subcarriers * qam_order / 8 + 1);
  std::vector<cf32> data(n_subcarriers);
  std::vector<cf32> symbols(n_subcarriers);
  std::vector<float> noise_vars(n_subcarriers);
  std::vector<int8_t> llr(n_subcarriers * qam_order);
  Information known;
  Information known_less_snr;
  Information estimated;

  for (int slot = 0; slot < n_slots; ++slot) {
    send_qpsk(signal, random, sent);
    std::generate(bits.begin(), bits.end(), [&] { return static_cast<uint8_t>(random()); });
    std::array<std::vector<size_t>, kSymbolsPerSlot> positions;
    size_t n_data = 0;
    for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
      positions[l] = data_positions(signal, l);
      const std::span<cf32> mapped = std::span(data).first(positions[l].size());
      map(qam_order, bits.data(), n_data, 1, mapped);
      for (size_t i = 0; i < mapped.size(); ++i) {
        sent.symbol(0, l)[positions[l][i]] = mapped[i];
      }
      n_data += mapped.size();
    }
    const std::vector<Response> responses = source(n_antennas, n_subcarriers, random);

    const std::mt19937_64 before_noise = random;
    for (const bool less_snr : {false, true}) {
      random = before_noise;
      const double noise_var = std::pow(10, (less_snr ? kStepDb - snr_db : -snr_db) / 10);
      receive(sent, responses, noise_var, random, received);
      if (!less_snr) {
        estimator.estimate(received, signal, estimate);
      }
      size_t first_bit = 0;
      for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
        const size_t n = positions[l].size();
        const std::span<const cf32> equalized(symbols.data(), n);
        const std::span<const float> variances(noise_vars.data(), n);
        const std::span<int8_t> soft(llr.data(), n * qam_order);
        for (size_t i = 0; i < n; ++i) {
          const size_t k = positions[l][i];
          cf64 sum{};
          double power = 0;
          for (size_t a = 0; a < n_antennas; ++a) {
            const cf64 h = responses[a].at(l, k);
            sum += std::conj(h) * cf64(received.symbol(a, l)[k]);
            power += std::norm(h);
          }
          symbols[i] = cf32(sum / power);
          noise_vars[i] = static_cast<float>(noise_var / power);
        }
        demap(qam_order, equalized, variances, kLlrScale, soft);
        (less_snr ? known_less_snr : known).add(soft, bits.data(), first_bit);
        if (!less_snr) {
          EXPECT_EQ(equalize(received, estimate, l, symbols, noise_vars), n);
          demap(qam_order, equalized, variances, kLlrScale, soft);
          estimated.add(soft, bits.data(), first_bit);
        }
        first_bit += n * qam_order;
      }
    }
    known.end_slot();
    known_less_snr.end_slot();
    estimated.end_slot();
  }
  return {kStepDb * (known.per_bit() - estimated.per_bit()) /
              (known.per_bit() - known_less_snr.per_bit()),
          known.per_bit()};
}

}  // namespace gstack::phy::test
