#include "phy/processor/ul_schedule.h"

#include <algorithm>

#include "phy/ofdm/symbol_timing.h"
#include "phy/uplink/pusch_receiver.h"

namespace gstack::phy {
namespace {

constexpr int64_t kSlotNs = 500'000;
constexpr int64_t kWakeNs = 37'000;
constexpr int64_t kUciNs = 10'000;             // a PUCCH, or the UCI of a PUSCH
constexpr int64_t kLatestArrivalNs = 150'000;  // from the end of a slot to its samples
constexpr int64_t kReportNs = 180'000;         // 30 us of work and the longest wake-up
constexpr int64_t kPlanMarginNs = 75'000;

}  // namespace

void UlSchedule::configure(const CellContext& cell) noexcept {
  const bool is_20_mhz = cell.config.carrier_n_rb <= 51 && cell.config.fft_size <= 768;
  budget_ = is_20_mhz ? Budget{.ofdm_symbol_ns = 5'000, .pusch_ns = 40'000, .prach_ns = 75'000}
                      : Budget{.ofdm_symbol_ns = 10'000, .pusch_ns = 80'000, .prach_ns = 150'000};
  cell_ = &cell;
}

int64_t UlSchedule::start_ns(SlotPoint slot) const noexcept {
  const int64_t on_air = slot_count_at(clock_.sample_now(), cell_->slot_samples);
  return clock_.slot_start_ns(slot_count_near(slot, on_air));
}

int64_t UlSchedule::deadline_ns(SlotPoint pusch_due) const noexcept {
  return start_ns(pusch_due) - kReportNs;
}

int64_t UlSchedule::plan_deadline_ns(SlotPoint pusch_due) const noexcept {
  return deadline_ns(pusch_due) - kPlanMarginNs;
}

int64_t UlSchedule::rate_recovery_ns(const PuschPdu& pdu, const PuschGrant& grant) noexcept {
  // Cycles at 2.1 GHz: the upper limit of what phy_rate_match_bench has measured (phy.md 5.4).
  int64_t cycles = 500 + int64_t{grant.g_bits} * 9 / 20;
  if (pdu.new_data) {  // the soft buffer is cleared
    cycles += int64_t{grant.segmentation.n_blocks} * grant.segmentation.n_cb / 5;
  }
  return cycles * 10 / 21;
}

int64_t UlSchedule::front_end_ns(const UlTtiRequest& request) const noexcept {
  const auto n_uci = static_cast<int64_t>(request.pucch.size()) +
                     std::count_if(request.pusch.begin(), request.pusch.end(),
                                   [](const PuschPdu& pdu) noexcept { return has_uci(pdu); });
  return n_uci * kUciNs + (request.pusch.empty() ? 0 : budget_.pusch_ns);
}

int64_t UlSchedule::earliest_ready_ns(const ComingSlot& coming) const noexcept {
  return start_ns(coming.request->slot) + kSlotNs + budget_.ofdm_symbol_ns + kWakeNs +
         front_end_ns(*coming.request);
}

UlBusyWindows UlSchedule::busy_windows(const ComingSlot* coming, int64_t prach_ns) const noexcept {
  UlBusyWindows windows;
  const auto window = [](int64_t begin_ns, int64_t length_ns) noexcept {
    return BusyWindow{.begin_ns = static_cast<uint64_t>(begin_ns),
                      .end_ns = static_cast<uint64_t>(begin_ns + length_ns)};
  };
  if (prach_ns != 0) {
    windows.l1_rx.push_back(window(prach_ns, budget_.prach_ns));
  }
  if (coming == nullptr) {
    return windows;
  }
  const int64_t slot_ns = start_ns(coming->request->slot);
  const uint16_t symbols = cell_->symbols.ul[coming->request->slot.slot];
  for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
    if ((symbols >> l & 1) != 0) {
      const auto end = static_cast<int64_t>(symbol_start(cell_->config.fft_size, l + 1));
      windows.l1_rx.push_back(
          window(slot_ns + kSlotNs * end / cell_->slot_samples + kLatestArrivalNs,
                 budget_.ofdm_symbol_ns));
    }
  }
  const int64_t begin_ns = slot_ns + kSlotNs + kLatestArrivalNs + budget_.ofdm_symbol_ns + kWakeNs;
  if (!coming->request->prach.empty()) {
    windows.l1_rx.push_back(window(begin_ns, budget_.prach_ns));
  }
  // The PRACH of the slot before can begin between two symbols of this one.
  std::sort(
      windows.l1_rx.begin(), windows.l1_rx.end(),
      [](const BusyWindow& a, const BusyWindow& b) noexcept { return a.begin_ns < b.begin_ns; });
  int64_t length_ns = front_end_ns(*coming->request);
  for (const GrantedPusch& pusch : coming->puschs) {
    length_ns += rate_recovery_ns(*pusch.pdu, *pusch.grant);
  }
  windows.l1_ul.push_back(window(begin_ns, length_ns));
  return windows;
}

}  // namespace gstack::phy
