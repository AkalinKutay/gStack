#include "phy/uplink/pusch_receiver.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <span>

#include "phy/common/llr.h"
#include "phy/modulation/demapper.h"
#include "phy/polar/encoder_uci.h"
#include "phy/sequences/gold.h"
#include "phy/uplink/channel_est_kernels.h"
#include "phy/uplink/equalizer.h"

namespace gstack::phy {
namespace {

using detail::to_db;

constexpr size_t kMaxQamOrder = 8;

// Mean energy of the smoothed channel estimates over the energy that noise alone leaves in them:
// about 1 where nothing was sent (phy.md 3.3, PUSCH DTX). The estimates of the DM-RS symbols of a
// hop are added up before they are squared. What the carrier frequency offset turns between them,
// at most 0.8 rad at 380 Hz, costs less than the noise of every symbol for itself would.
float dmrs_ratio(const ChannelEstimate& estimate, const UplinkSignal& signal) noexcept {
  const detail::ChannelEstKernels& kernels = detail::channel_est_kernels();
  float sum = 0;
  for (const UplinkHop& layout : signal.hops) {
    const ChannelEstimate::Hop& hop = *estimate.hop_of(layout.first_symbol);
    for (size_t a = 0; a < estimate.n_antennas(); ++a) {
      float energy = 0;
      for (size_t i = 0; i < hop.n_dmrs; ++i) {
        const std::span<const cf32> x = estimate.channel(a, hop.first_dmrs + i);
        for (size_t j = 0; j <= i; ++j) {
          const std::span<const cf32> y = estimate.channel(a, hop.first_dmrs + j);
          const float product = kernels.dot(x.data(), y.data(), x.size()).real();
          energy += i == j ? product : 2 * product;
        }
      }
      sum += energy / static_cast<float>(hop.n_dmrs * estimate.channel(a, 0).size());
    }
  }
  const auto n = static_cast<float>(signal.hops.size() * estimate.n_antennas());
  return sum / n / std::max(estimate.error_var(), 1e-30F);
}

// The level that dmrs_ratio() exceeds in 1 % of all cases where nothing was sent. In noise it is a
// quotient of two independent energies: that of the values that the estimates consist of, and that
// of all the others among the received pilots. Its distribution is that of F with twice as many
// degrees of freedom as complex values.
float least_dmrs_ratio(const PuschGrant& grant, size_t n_antennas) noexcept {
  // The filters let one value through for every 1 / 0.31 resource blocks, but at least one for a
  // block.
  constexpr float kValuesPerRb = 0.31F;
  constexpr float kPilotsPerRb = 6;
  // The estimator turns the pilots by the delay and the frequency offset that fit them best, noise
  // or not. Two real numbers that are fitted bring in as much energy as one more complex value. A
  // block of a single resource block needs half a value more.
  //
  // Measured with noise for 1 to 106 resource blocks, one or two blocks, all patterns of DM-RS and
  // both numbers of antennas: this level is 0.98 to 1.1 times the right one, and up to 1.3 times
  // for 2 and 3 resource blocks.
  constexpr float kFitted = 1;
  constexpr float kFittedMoreAtOneRb = 0.5F;
  float values = 0;
  float n_rb = 0;
  float fitted = kFitted;
  for (const RbBlock& block : grant.signal.blocks) {
    values += std::max(1.0F, kValuesPerRb * block.n_rb);
    n_rb += block.n_rb;
    fitted = block.n_rb == 1 ? kFitted + kFittedMoreAtOneRb : fitted;
  }
  uint32_t dmrs = 0;
  for (const UplinkHop& hop : grant.signal.hops) {
    dmrs |= hop.dmrs_symbol_mask;
  }
  const auto antennas = static_cast<float>(n_antennas);
  const float symbols = antennas * static_cast<float>(std::popcount(dmrs));
  const float in_estimate = values * antennas * static_cast<float>(grant.signal.hops.size());
  const float in_signal = in_estimate + fitted;
  const float in_noise = (kPilotsPerRb * n_rb - values) * symbols - 1;

  // E. Paulson, "An Approximate Normalization of the Analysis of Variance Distribution", Annals of
  // Mathematical Statistics 13(2), 1942: the cube root of F is nearly the quotient of two normal
  // variables. Within 1 % of the exact level from one resource block on.
  constexpr float kNormalLevel = 2.3263479F;  // exceeded in 1 % of all cases
  constexpr float kSquare = kNormalLevel * kNormalLevel;
  const float x = 1 / (9 * in_signal);
  const float y = 1 / (9 * in_noise);
  const float a = (1 - y) * (1 - y) - kSquare * y;
  const float b = (1 - x) * (1 - y);
  const float c = (1 - x) * (1 - x) - kSquare * x;
  const float root = (b + std::sqrt(b * b - a * c)) / a;
  return root * root * root * in_signal / in_estimate;
}

// Mean over the symbols with DM-RS and the antennas of the energy in all resource blocks.
float mean_energy(const ResourceGrid& grid, const UplinkSignal& signal) noexcept {
  const detail::ChannelEstKernels& kernels = detail::channel_est_kernels();
  float sum = 0;
  size_t n_symbols = 0;
  for (const UplinkHop& hop : signal.hops) {
    for (size_t l = hop.first_symbol; l < size_t{hop.first_symbol} + hop.n_symbols; ++l) {
      if ((uint32_t{hop.dmrs_symbol_mask} >> l & 1U) == 0) {
        continue;
      }
      ++n_symbols;
      for (size_t a = 0; a < grid.n_antennas(); ++a) {
        for (const RbBlock& block : signal.blocks) {
          const cf32* const first =
              grid.symbol(a, l).data() +
              static_cast<size_t>(block.first_rb + hop.rb_shift) * kSubcarriersPerRb;
          sum += kernels.dot(first, first, block.n_rb * kSubcarriersPerRb).real();
        }
      }
    }
  }
  return sum / static_cast<float>(n_symbols * grid.n_antennas());
}

}  // namespace

CrcEntry crc_not_processed(const PuschPdu& pdu) noexcept {
  CrcEntry entry{};
  entry.handle = pdu.handle;
  entry.rnti = pdu.rnti;
  entry.harq_id = pdu.harq_id;
  entry.pusch = {.state = DetState::NotProcessed, .margin_db = 0};
  return entry;
}

UciEntry uci_not_processed(const PuschPdu& pdu) noexcept {
  UciEntry entry{};
  entry.handle = pdu.handle;
  entry.rnti = pdu.rnti;
  entry.source = UciEntry::Source::Pusch;
  uint16_t offset = 0;
  const auto part = [&](uint16_t n_bits) noexcept {
    const UciPart value{.bit_offset = offset,
                        .n_bits = n_bits,
                        .crc = CrcStatus::NotPresent,
                        .detection = {.state = DetState::NotProcessed, .margin_db = 0}};
    offset = static_cast<uint16_t>(offset + n_bits);
    return value;
  };
  entry.harq = part(pdu.uci.harq_bits);
  entry.sr = part(0);
  entry.csi1 = part(pdu.uci.csi1_bits);
  entry.csi2 = part(pdu.uci.csi2_bits);
  return entry;
}

PuschReception::PuschReception(size_t max_n_rb)
    : llr_(kMaxQamOrder * kSymbolsPerSlot * kSubcarriersPerRb * max_n_rb) {}

PuschReceiver::PuschReceiver(size_t max_antennas, size_t max_n_rb)
    : estimator_(max_n_rb),
      estimate_(max_antennas, max_n_rb),
      uci_(max_n_rb),
      symbols_(kSubcarriersPerRb * max_n_rb),
      noise_var_(symbols_.size()),
      sequence_(kMaxQamOrder * kSymbolsPerSlot * symbols_.size() / 8) {}

void PuschReceiver::receive(const ResourceGrid& grid, const PuschPdu& pdu, const PuschGrant& grant,
                            PuschReception& out) noexcept {
  estimator_.estimate(grid, grant.signal, estimate_);
  const float margin_db =
      to_db(dmrs_ratio(estimate_, grant.signal) / least_dmrs_ratio(grant, grid.n_antennas()));
  const bool present = margin_db >= 0;

  CrcEntry& crc = out.crc;
  crc = crc_not_processed(pdu);
  crc.pusch = {.state = present ? DetState::Present : DetState::Dtx, .margin_db = margin_db};
  crc.n_cb = grant.segmentation.n_blocks;
  const float signal = estimate_.channel_power();
  // Below -30 dB nothing can be measured.
  crc.sinr_db = to_db(std::clamp(signal / std::max(estimate_.noise_var(), 1e-30F), 1e-3F, 1e6F));
  crc.rsrp_dbfs = to_db(signal);
  crc.rssi_dbfs = to_db(mean_energy(grid, grant.signal));
  crc.cfo_hz = estimate_.cfo_hz();
  crc.timing_offset_ns = static_cast<int32_t>(std::lrint(estimate_.timing_offset_ns()));

  const bool with_uci = has_uci(pdu);
  if (with_uci) {
    out.uci = uci_not_processed(pdu);
    out.uci.sinr_db = crc.sinr_db;
    out.uci.rssi_dbfs = crc.rssi_dbfs;
    out.uci.timing_offset_ns = crc.timing_offset_ns;
  }
  if (!present) {
    out.n_llr_ = 0;
    for (UciPart* const part : {&out.uci.harq, &out.uci.csi1, &out.uci.csi2}) {
      if (with_uci && part->n_bits != 0) {
        part->crc = part->n_bits < kMinPolarUciBits ? CrcStatus::NotPresent : CrcStatus::Fail;
        part->detection = crc.pusch;
      }
    }
    return;
  }

  const std::span<int8_t> llr =
      std::span(out.llr_).first(size_t{grant.n_re_total} * grant.qam_order);
  demodulate(grid, pdu, grant, llr);
  if (with_uci) {
    uci_.receive(grant, llr, sequence_.data(), margin_db, out.uci);
  }
  out.n_llr_ = grant.g_bits;
}

void PuschReceiver::demodulate(const ResourceGrid& grid, const PuschPdu& pdu,
                               const PuschGrant& grant, std::span<int8_t> llr) noexcept {
  // TS 38.211 V17.11.0 6.3.1.1.
  gold_bits((uint32_t{pdu.rnti} << 15) + pdu.data_scrambling_id, 0, llr.size(), sequence_.data());
  size_t end = 0;
  size_t descrambled = 0;
  for (size_t i = 0; i < grant.n_symbols; ++i) {
    const size_t n = equalize(grid, estimate_, grant.first_symbol + i, symbols_, noise_var_);
    GSTACK_ASSERT(n == grant.n_re[i]);
    const size_t n_llr = n * grant.qam_order;
    demap(grant.qam_order, std::span(symbols_).first(n), std::span(noise_var_).first(n), kLlrScale,
          llr.subspan(end, n_llr));
    end += n_llr;
    // While the LLRs are in the L1 cache, but up to a whole byte of the sequence.
    const size_t whole = i + 1U == grant.n_symbols ? end : end / 8 * 8;
    descramble(sequence_.data() + descrambled / 8, llr.subspan(descrambled, whole - descrambled));
    descrambled = whole;
  }
}

}  // namespace gstack::phy
