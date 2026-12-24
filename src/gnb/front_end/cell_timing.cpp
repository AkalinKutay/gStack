#include "gnb/front_end/cell_timing.h"

#include <algorithm>
#include <string>

namespace gstack::gnb {
namespace {

constexpr int64_t kSymbols = 14, kAllSymbols = (1 << kSymbols) - 1;
constexpr uint64_t kTcPerSecond = 480'000ULL * 4096;  // TS 38.211 V17.11.0 4.1

// First sample of symbol l of a slot, 30 kHz and normal cyclic prefix. The prefix of symbol 0 is
// 16 * kappa * Tc longer than the others (TS 38.211 V17.11.0 5.3.1), 1/960 of a slot.
int64_t symbol_start(int64_t l, int64_t slot_samples) noexcept {
  const int64_t extra = slot_samples / 960;
  return l == 0 ? 0 : extra + l * ((slot_samples - extra) / kSymbols);
}

Error invalid(const std::string& reason) {
  return Error{Errc::invalid_argument, "cell timing: " + reason};
}

}  // namespace

Result<CellTiming> CellTiming::create(const Config& config) {
  const int64_t slot = config.slot_samples;
  // 14 symbols and the longer prefix are whole numbers of samples.
  if (slot == 0 || slot % 1920 != 0 || slot * 2000 != config.sample_rate_hz) {
    return invalid("a slot of " + std::to_string(slot) + " samples at " +
                   std::to_string(config.sample_rate_hz) + " Hz");
  }
  const uint64_t n_ta = uint64_t{config.n_ta_offset_tc} * config.sample_rate_hz;
  if (n_ta % kTcPerSecond != 0) return invalid("N_TA,offset is not a whole number of samples");

  const phy::TddPattern& tdd = config.tdd;
  const int64_t period = tdd.period_slots;
  // The pattern repeats from the start of a frame (TS 38.213 V17.14.0 11.1).
  if (period == 0 || kSlotsPerFrame % period != 0) {
    return invalid("a TDD period of " + std::to_string(period) + " slots");
  }
  const bool has_ul = tdd.ul_slots != 0 || tdd.ul_symbols != 0;
  if (tdd.dl_symbols >= kSymbols || tdd.ul_symbols >= kSymbols ||
      tdd.dl_slots + (tdd.dl_symbols != 0 ? 1 : 0) > period ||
      tdd.ul_slots + (tdd.ul_symbols != 0 ? 1 : 0) > period ||
      (tdd.dl_slots * kSymbols + tdd.dl_symbols) + (tdd.ul_slots * kSymbols + tdd.ul_symbols) >
          period * kSymbols) {
    return invalid("the TDD pattern does not fit its period");
  }
  if (tdd.dl_slots == 0 && tdd.dl_symbols == 0) return invalid("no DL symbols");

  CellTiming timing;
  timing.slot_samples_ = config.slot_samples;
  timing.tx_lead_ = config.tx_lead_samples;
  timing.n_ta_ = static_cast<int64_t>(n_ta / kTcPerSecond);
  timing.plans_.resize(static_cast<size_t>(period));

  // One burst per period, on the sample axis of the period: [-lead, dl_end + tail).
  const int64_t length = period * slot;
  const int64_t dl_end = tdd.dl_slots * slot + symbol_start(tdd.dl_symbols, slot);
  const int64_t ul_begin =
      length - (tdd.ul_slots + (tdd.ul_symbols != 0 ? 1 : 0)) * slot +
      (tdd.ul_symbols != 0 ? symbol_start(kSymbols - tdd.ul_symbols, slot) : 0);
  const bool always_on = dl_end == length;
  const int64_t burst_end = always_on ? length : dl_end + config.tx_tail_samples;
  const int64_t burst_begin = always_on ? length : length - config.tx_lead_samples;
  if (!always_on && burst_end >= burst_begin) return invalid("no gap between two bursts");
  if (has_ul && burst_end > ul_begin - timing.n_ta_) {
    return invalid("the transmitter is still on when the UL begins");
  }
  if (config.tx_lead_samples > slot) return invalid("the lead of a burst is longer than a slot");
  if (has_ul && config.tx_lead_samples > timing.n_ta_) {
    return invalid("the transmitter is on before the UL ends");
  }

  for (int64_t s = 0; s < period; ++s) {
    SlotPlan& plan = timing.plans_[static_cast<size_t>(s)];
    if (s < tdd.dl_slots) {
      plan.dl_symbols = static_cast<uint16_t>(kAllSymbols);
    } else if (s == tdd.dl_slots) {
      plan.dl_symbols = static_cast<uint16_t>((1 << tdd.dl_symbols) - 1);
    }
    if (s >= period - tdd.ul_slots) {
      plan.ul_symbols = static_cast<uint16_t>(kAllSymbols);
    } else if (s == period - tdd.ul_slots - 1) {
      plan.ul_symbols =
          static_cast<uint16_t>(kAllSymbols & ~((1 << (kSymbols - tdd.ul_symbols)) - 1));
    }

    const int64_t begin = s * slot;
    if (begin < burst_end) {
      plan.burst_end = static_cast<uint32_t>(std::min(burst_end - begin, slot));
      plan.burst_continues = always_on || burst_end > begin + slot;
    }
  }
  return timing;
}

}  // namespace gstack::gnb
