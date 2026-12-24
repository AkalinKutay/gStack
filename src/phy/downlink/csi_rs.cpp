#include "phy/downlink/csi_rs.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <span>

#include "phy/common/limits.h"
#include "phy/sequences/gold.h"
#include "phy/sequences/reference_signals.h"

namespace gstack::phy {
namespace {

constexpr uint32_t kMaxPerRb = 3;  // REs, density 3

// CSI-ResourcePeriodicityAndOffset, TS 38.331 V17.18.0 6.3.2.
constexpr std::array<uint16_t, 13> kPeriods = {4, 5, 8, 10, 16, 20, 32, 40, 64, 80, 160, 320, 640};
// The SFN may wrap in the middle of no period.
static_assert(std::ranges::all_of(kPeriods, [](uint16_t period) {
  return kSlotsPerFrame * kFrames % period == 0;
}));

}  // namespace

std::optional<CsiRsGenerator> CsiRsGenerator::create(const ConfigRequest& cell) noexcept {
  if (cell.carrier_n_rb > kMaxCarrierRb) {
    return std::nullopt;
  }
  CsiRsGenerator generator(cell.offset_to_carrier, cell.carrier_n_rb);
  for (const PeriodicCsiRs& resource : cell.periodic_csi_rs) {
    if (!generator.is_valid(resource.pdu) ||
        std::ranges::find(kPeriods, resource.period_slots) == kPeriods.end() ||
        resource.offset_slots >= resource.period_slots) {
      return std::nullopt;
    }
    generator.periodic_.push_back(resource);
  }
  return generator;
}

bool CsiRsGenerator::is_valid(const CsiRsPdu& pdu) const noexcept {
  if (pdu.type == kCsiRsZeroPower) {
    return true;
  }
  const bool row_known =
      (pdu.row == 1 && pdu.density == kDensityThree && pdu.freq_bitmap < 1U << 4) ||
      (pdu.row == 2 && pdu.type == kCsiRsNonZeroPower && pdu.density <= kDensityOne &&
       pdu.freq_bitmap < 1U << 12);
  return pdu.type <= kCsiRsNonZeroPower && row_known && std::has_single_bit(pdu.freq_bitmap) &&
         pdu.cdm_type == kCdmNone && pdu.l0 < kSymbolsPerSlot && pdu.scrambling_id < 1024 &&
         std::isfinite(pdu.power_offset_db) && pdu.n_rb != 0 &&
         pdu.start_crb >= offset_to_carrier_ &&
         uint32_t{pdu.start_crb} + pdu.n_rb <= uint32_t{offset_to_carrier_} + n_rb_;
}

void CsiRsGenerator::write_periodic(SlotPoint slot, ResourceGrid& grid) const noexcept {
  const auto in_period = static_cast<uint32_t>(slot.sfn * kSlotsPerFrame + slot.slot);
  for (const PeriodicCsiRs& resource : periodic_) {
    // TS 38.211 V17.11.0 7.4.1.5.3.
    if (in_period % resource.period_slots == resource.offset_slots) {
      write_res(slot.slot, resource.pdu, grid);
    }
  }
}

bool CsiRsGenerator::write(SlotPoint slot, const CsiRsPdu& pdu, ResourceGrid& grid) const noexcept {
  if (!is_valid(pdu)) {
    return false;
  }
  write_res(slot.slot, pdu, grid);
  return true;
}

// TS 38.211 V15.8.0 7.4.1.5.3 (the formula is not legible in V17.11.0): in CRB n, subcarrier k
// carries r(floor(n rho) + floor(k rho / 12)). With one of the two densities of a row, the REs of
// the resource are a run of r(m) without gaps.
void CsiRsGenerator::write_res(uint32_t slot, const CsiRsPdu& pdu,
                               ResourceGrid& grid) const noexcept {
  if (pdu.type == kCsiRsZeroPower) {
    return;
  }
  GSTACK_ASSERT(grid.n_rb() == n_rb_);
  const uint32_t end = uint32_t{pdu.start_crb} + pdu.n_rb;
  uint32_t first = pdu.start_crb;
  uint32_t step = 1;    // CRBs
  uint32_t per_rb = 1;  // REs, 4 subcarriers apart
  if (pdu.density == kDensityThree) {
    per_rb = 3;
  } else if (pdu.density != kDensityOne) {
    step = 2;
    first += first % 2 == (pdu.density == kDensityHalfOdd ? 1U : 0U) ? 0U : 1U;
  }
  if (first >= end) {
    return;
  }

  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-member-init): only the part that is written is read
  std::array<cf32, kMaxCarrierRb * kMaxPerRb> sequence;
  const uint32_t n_crb = (end - first + step - 1) / step;
  gold_qpsk(csi_rs_c_init(slot, pdu.l0, pdu.scrambling_id), first / step * per_rb,
            std::pow(10.0F, pdu.power_offset_db / 20),
            std::span(sequence).first(size_t{n_crb} * per_rb));

  const auto subcarrier = static_cast<uint32_t>(std::countr_zero(pdu.freq_bitmap));
  const std::span<cf32> symbol = grid.symbol(0, pdu.l0);
  const cf32* from = sequence.data();
  for (uint32_t crb = first; crb < end; crb += step) {
    const size_t rb = size_t{crb - offset_to_carrier_} * kSubcarriersPerRb;
    for (uint32_t i = 0; i < per_rb; ++i) {
      symbol[rb + subcarrier + size_t{4} * i] = *from++;
    }
  }
}

}  // namespace gstack::phy
