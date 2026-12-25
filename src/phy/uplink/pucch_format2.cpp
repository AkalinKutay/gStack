#include "phy/uplink/pucch_format2.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <span>

#include "phy/common/llr.h"
#include "phy/modulation/demapper.h"
#include "phy/polar/encoder_uci.h"
#include "phy/sequences/gold.h"
#include "phy/uplink/pucch_kernels.h"

namespace gstack::phy::detail {
namespace {

// False alarms, phy.md 3.4, step 7. From 12 bits on the CRC catches most of what the DM-RS let
// through.
constexpr double kDmrsFalseAlarm = 0.05;
// Up to 11 bits the correlation with the best codeword takes the place of the CRC, and both make
// 0.2 * 0.05 = 1 %. Half of the bits that noise makes are ACKs: DTX to ACK is 0.5 %, half of what
// TS 38.104 V17.23.0 8.3.1.2 allows. Of all ways to share the 1 % this one loses the fewest
// signals, or nearly so, for all sizes: a few DM-RS alone cannot tell a weak signal from noise.
constexpr double kShortDmrsFalseAlarm = 0.2;
constexpr double kCodewordFalseAlarm = 0.05;

struct Shape {
  size_t n_symbols, n_hops;
};
constexpr std::array<Shape, 3> kShapes = {{{1, 1}, {2, 2}, {2, 1}}};
size_t shape_of(const PucchLayout& layout) noexcept {
  return layout.n_symbols == 1 ? 0 : layout.n_hops == 2 ? 1 : 2;
}

}  // namespace

PucchFormat2::PucchFormat2() {
  for (size_t n_rb = 1; n_rb <= kMaxFormat2Rbs; ++n_rb) {
    for (size_t n_rx = 1; n_rx <= kMaxPucchRx; ++n_rx) {
      for (size_t i = 0; i < kShapes.size(); ++i) {
        const PucchChannel::Dimensions dims =
            channel_.dimensions(n_rb, n_rx, kShapes[i].n_symbols, kShapes[i].n_hops);
        for (const bool coded : {false, true}) {
          // The union bound over the windows.
          const double per_window =
              (coded ? kDmrsFalseAlarm : kShortDmrsFalseAlarm) / PucchChannel::kWindows;
          ratio_thresholds_[coded ? 1 : 0][n_rb - 1][n_rx - 1][i] =
              static_cast<float>(energy_ratio_threshold(dims.signal, dims.noise, per_window));
        }
      }
    }
  }
  for (size_t bits = 3; bits <= kMaxShortBlockBits; ++bits) {
    // The codewords come in pairs of opposite signs, one pair for each direction.
    const double per_direction = kCodewordFalseAlarm / static_cast<double>(1U << (bits - 1));
    for (size_t i = 0; i < 2; ++i) {
      const size_t n = size_t{16} << i;
      // The decoder counts 32 values; those that were not received are 0.
      correlation_thresholds_[i][bits] = static_cast<float>(
          correlation_threshold(n, per_direction) * std::sqrt(static_cast<double>(n) / 32));
    }
  }
}

PucchResult PucchFormat2::receive(const ResourceGrid& grid, const PucchPdu& pdu,
                                  const PucchLayout& layout, uint8_t* payload) noexcept {
  PucchChannel::Measured measured = channel_.measure(grid, pdu, layout);
  const size_t n_bits = size_t{pdu.harq_bits} + pdu.sr_bits + pdu.csi1_bits;
  const bool coded = n_bits >= kMinPolarUciBits;  // with a CRC
  const float ratio =
      measured.ratio /
      ratio_thresholds_[coded ? 1 : 0][pdu.n_rb - 1U][grid.n_antennas() - 1][shape_of(layout)];
  float received = 0;
  for (size_t i = 0; i < pdu.n_symbols; ++i) {
    for (size_t a = 0; a < grid.n_antennas(); ++a) {
      received += pucch_kernels().energy(grid.symbol(a, pdu.start_symbol + i).data() +
                                             layout.first_rb[layout.hop_of(i)] * kSubcarriersPerRb,
                                         pdu.n_rb * kSubcarriersPerRb);
    }
  }
  PucchResult result{
      .state = DetState::Dtx,
      .crc = coded ? CrcStatus::Fail : CrcStatus::NotPresent,
      .margin_db = to_finite_db(ratio),
      .sinr_db = to_sinr_db(measured.signal, measured.noise),
      .rssi_dbfs = to_finite_db(received / static_cast<float>(pdu.n_symbols * grid.n_antennas())),
      .timing_offset_ns = measured.timing_offset_ns};
  if (ratio < 1) {
    return result;
  }

  const size_t n_symbols = size_t{8} * pdu.n_symbols * pdu.n_rb;
  const std::span<cf32> symbols = std::span(symbols_).first(n_symbols);
  const std::span<float> noise_var = std::span(noise_var_).first(n_symbols);
  const std::span<int8_t> llr = std::span(llr_).first(2 * n_symbols);
  std::fill(noise_var.begin(), noise_var.end(),
            channel_.equalize(grid, pdu, layout, measured, symbols));
  result.sinr_db = to_sinr_db(measured.signal, measured.noise);
  demap(2, symbols, noise_var, kLlrScale, llr);
  // TS 38.211 V17.11.0 6.3.2.5.1.
  std::array<uint8_t, 2 * kMaxSymbols / 8> scrambling;  // NOLINT(*-member-init)
  GSTACK_ASSERT(llr.size() <= 8 * scrambling.size());   // g++ does not see it with LTO
  gold_bits((uint32_t{pdu.rnti} << 15) + pdu.data_scrambling_id, 0, llr.size(), scrambling.data());
  descramble(scrambling.data(), llr);

  if (coded) {
    result.state = DetState::Present;
    result.crc = polar_.decode_uci(n_bits, llr.size(), llr.data(), payload) ? CrcStatus::Ok
                                                                            : CrcStatus::Fail;
    return result;
  }
  const ShortBlockResult decoded = short_block_decode(llr, n_bits);
  const float correlation =
      decoded.correlation / correlation_thresholds_[llr.size() < 32 ? 0 : 1][n_bits];
  result.margin_db = std::min(result.margin_db, to_finite_db(correlation * correlation));
  if (correlation >= 1) {
    result.state = DetState::Present;
    const uint32_t bits = decoded.c << (16 - n_bits);
    payload[0] = static_cast<uint8_t>(bits >> 8);
    payload[1] = static_cast<uint8_t>(bits);
  }
  return result;
}

}  // namespace gstack::phy::detail
