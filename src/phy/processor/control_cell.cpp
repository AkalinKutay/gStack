#include "phy/processor/control_cell.h"

#include <algorithm>
#include <cmath>

#include "phy/common/frequency.h"
#include "phy/ldpc/ul_plan.h"
#include "phy/ofdm/symbol_timing.h"

namespace gstack::phy {
namespace {

// The fields of ConfigRequest in the order of their declaration (phy.md 6.3).
enum Field : uint32_t {
  kNone,
  kPhysCellId,
  kDlCarrierCenter,
  kUlCarrierCenter,
  kDlPointA,
  kUlPointA,
  kSsbArfcn,
  kOffsetToCarrier,
  kCarrierNRb,
  kScsMu,
  kSampleRate,
  kFftSize,
  kNTx,
  kNRx,
  kNTaOffset,
  kDlLeadSlots,
  kDmrsTypeAPosition,
  kTdd,
  kSsb,
  kPrach,
  kPeriodicCsiRs,
  kDlRms,
  kMaxUe,
  kUlHarqProcesses,
  kLdpcMaxIterations
};

constexpr uint32_t kSubcarrierHz = 30'000;
constexpr uint64_t kTcPerSecond = 480'000ULL * 4096;            // TS 38.211 V17.11.0 4.1
constexpr uint16_t kRb20Mhz = 51, kRb40Mhz = 106;               // TS 38.104 V17.23.0 Table 5.3.2-1
constexpr uint32_t kBudget20MhzUs = 120, kBudget40MhzUs = 220;  // phy.md 6.4
// tx_slot has 8 places. L1 fills it up to the slot of the newest tick, dl_lead_slots + 2 ahead of
// the one on air, while radio-tx may still send the slot before that one, which stays in the ring:
// dl_lead_slots + 4 slots.
constexpr uint8_t kMaxDlLeadSlots = 4;

CarrierLayout dl_carrier(const ConfigRequest& cell) noexcept {
  return {.center_arfcn = cell.dl_carrier_center_arfcn,
          .offset_to_carrier = cell.offset_to_carrier,
          .n_rb = cell.carrier_n_rb};
}

OfdmConfig ofdm_config(const ConfigRequest& cell, uint32_t center_arfcn) noexcept {
  return {.n_rb = cell.carrier_n_rb,
          .fft_size = cell.fft_size,
          .carrier_hz = arfcn_to_hz(center_arfcn)};
}

bool is_n_ta_offset(const ConfigRequest& cell) noexcept {
  const uint64_t scaled = uint64_t{cell.n_ta_offset_tc} * cell.sample_rate_hz;
  return scaled % kTcPerSecond == 0 && scaled / kTcPerSecond < slot_samples(cell.fft_size);
}

bool is_ssb(const ConfigRequest& cell, const TddSymbols& symbols) noexcept {
  const std::optional<SsbEncoder> encoder = SsbEncoder::create(cell);
  if (!encoder) {
    return false;
  }
  // The SSBs of a period lie in one half of its first frame.
  for (int64_t n = 0; n < kSlotsPerFrame; ++n) {
    const SlotPoint slot = slot_point(n);
    if ((ssb_symbols(encoder->blocks(slot)) & ~symbols.dl[slot.slot]) != 0) {
      return false;
    }
  }
  return true;
}

bool are_periodic_csi_rs(const ConfigRequest& cell, const TddSymbols& symbols) noexcept {
  if (cell.periodic_csi_rs.size() > cell.periodic_csi_rs.capacity() ||
      !CsiRsGenerator::create(cell)) {
    return false;
  }
  return std::ranges::all_of(cell.periodic_csi_rs, [&](const PeriodicCsiRs& resource) {
    if (resource.pdu.type == kCsiRsZeroPower) {
      return true;
    }
    // Until the resource meets the same slot of the frame again.
    for (int64_t i = 0; i < kSlotsPerFrame; ++i) {
      const SlotPoint slot = slot_point(resource.offset_slots + i * resource.period_slots);
      if ((symbols.dl[slot.slot] >> resource.pdu.l0 & 1) == 0) {
        return false;
      }
    }
    return true;
  });
}

}  // namespace

bool is_valid(const TddPattern& tdd) noexcept {
  const size_t dl = kSymbolsPerSlot * tdd.dl_slots + tdd.dl_symbols;
  const size_t ul = kSymbolsPerSlot * tdd.ul_slots + tdd.ul_symbols;
  return tdd.period_slots != 0 && kSlotsPerFrame % tdd.period_slots == 0 &&
         tdd.dl_symbols < kSymbolsPerSlot && tdd.ul_symbols < kSymbolsPerSlot && dl != 0 &&
         dl + ul <= kSymbolsPerSlot * tdd.period_slots;
}

TddSymbols tdd_symbols(const TddPattern& tdd) noexcept {
  const size_t period = kSymbolsPerSlot * tdd.period_slots;
  const size_t dl_end = kSymbolsPerSlot * tdd.dl_slots + tdd.dl_symbols;
  const size_t ul_begin = period - (kSymbolsPerSlot * tdd.ul_slots + tdd.ul_symbols);
  TddSymbols symbols;
  for (size_t i = 0; i < kSymbolsPerSlot * kSlotsPerFrame; ++i) {
    const size_t slot = i / kSymbolsPerSlot;
    const auto bit = static_cast<uint16_t>(1U << (i % kSymbolsPerSlot));
    if (i % period < dl_end) {
      symbols.dl[slot] |= bit;
    } else if (i % period >= ul_begin) {
      symbols.ul[slot] |= bit;
    }
  }
  return symbols;
}

uint16_t ssb_symbols(uint8_t blocks) noexcept {
  // TS 38.213 V17.14.0 4.1, case C: block 2n begins in symbol 2 of its slot, block 2n + 1 in 8.
  constexpr uint32_t kFirstOfSlot = 0b01010101;
  uint16_t symbols = 0;
  if ((blocks & kFirstOfSlot) != 0) {
    symbols |= symbol_range(2, 4);
  }
  if ((blocks & ~kFirstOfSlot) != 0) {
    symbols |= symbol_range(8, 4);
  }
  return symbols;
}

uint16_t periodic_csi_rs_symbols(const ConfigRequest& cell, SlotPoint slot) noexcept {
  const auto number = static_cast<uint32_t>(slot.sfn * kSlotsPerFrame + slot.slot);
  uint16_t symbols = 0;
  for (const PeriodicCsiRs& resource : cell.periodic_csi_rs) {
    if (resource.pdu.type != kCsiRsZeroPower &&
        number % resource.period_slots == resource.offset_slots) {
      symbols |= symbol_range(resource.pdu.l0, 1);
    }
  }
  return symbols;
}

CellContext::CellContext(const ConfigRequest& cell) noexcept
    : config(cell),
      slot_samples(static_cast<uint32_t>(phy::slot_samples(cell.fft_size))),
      dl_budget_us(cell.carrier_n_rb <= kRb20Mhz && cell.fft_size <= 768 ? kBudget20MhzUs
                                                                         : kBudget40MhzUs),
      symbols(tdd_symbols(cell.tdd)),
      ssb(*SsbEncoder::create(cell)),
      pdcch(cell.offset_to_carrier),
      pdsch(*PdschEncoder::create(cell)),
      csi_rs(*CsiRsGenerator::create(cell)),
      tx(make_tx_tables(ofdm_config(cell, cell.dl_carrier_center_arfcn), cell.dl_rms_dbfs)),
      rx(make_rx_tables(ofdm_config(cell, cell.ul_carrier_center_arfcn))),
      prach(make_prach_tables(cell)) {}

// Each test may rely on the ones before it.
uint32_t find_invalid_field(const ConfigRequest& cell, const L1Options& limits) noexcept {
  if (cell.phys_cell_id >= 1008) {
    return kPhysCellId;
  }
  // The raster of n78 has a step of 2, TS 38.104 V17.23.0 Table 5.4.2.3-1.
  if (cell.dl_carrier_center_arfcn % 2 != 0) {
    return kDlCarrierCenter;
  }
  if (cell.ul_carrier_center_arfcn != cell.dl_carrier_center_arfcn) {
    return kUlCarrierCenter;
  }
  if (cell.dl_point_a_arfcn != point_a_arfcn(dl_carrier(cell))) {
    return kDlPointA;
  }
  if (cell.ul_point_a_arfcn != cell.dl_point_a_arfcn) {
    return kUlPointA;
  }
  if (!arfcn_to_gscn(cell.ssb_arfcn) || !place_ssb(dl_carrier(cell), cell.ssb_arfcn)) {
    return kSsbArfcn;
  }
  if (cell.offset_to_carrier > kMaxOffsetToCarrier) {
    return kOffsetToCarrier;
  }
  if ((cell.carrier_n_rb != kRb20Mhz && cell.carrier_n_rb != kRb40Mhz) ||
      cell.carrier_n_rb > limits.max_carrier_n_rb) {
    return kCarrierNRb;
  }
  if (cell.scs_mu != 1) {
    return kScsMu;
  }
  if (cell.sample_rate_hz != kSubcarrierHz * cell.fft_size ||
      cell.sample_rate_hz > limits.max_sample_rate_hz) {
    return kSampleRate;
  }
  if (!is_valid(ofdm_config(cell, cell.dl_carrier_center_arfcn)) ||
      cell.fft_size > limits.max_fft_size) {
    return kFftSize;
  }
  if (cell.n_tx != 1) {
    return kNTx;
  }
  if (cell.n_rx == 0 || cell.n_rx > limits.max_n_rx) {
    return kNRx;
  }
  if (!is_n_ta_offset(cell)) {
    return kNTaOffset;
  }
  // Without a lead the message would come after its last moment (phy.md 6.4).
  if (cell.dl_lead_slots == 0 || cell.dl_lead_slots > kMaxDlLeadSlots) {
    return kDlLeadSlots;
  }
  if (cell.dmrs_type_a_position != 2 && cell.dmrs_type_a_position != 3) {
    return kDmrsTypeAPosition;
  }
  if (!is_valid(cell.tdd)) {
    return kTdd;
  }
  const TddSymbols symbols = tdd_symbols(cell.tdd);
  if (!is_ssb(cell, symbols)) {
    return kSsb;
  }
  if (!is_valid_prach(cell)) {
    return kPrach;
  }
  if (!are_periodic_csi_rs(cell, symbols)) {
    return kPeriodicCsiRs;
  }
  if (!std::isfinite(cell.dl_rms_dbfs) || cell.dl_rms_dbfs >= 0) {
    return kDlRms;
  }
  if (cell.max_ue == 0 || cell.max_ue > limits.max_ue) {
    return kMaxUe;
  }
  if (cell.ul_harq_processes == 0 || cell.ul_harq_processes > limits.max_ul_harq) {
    return kUlHarqProcesses;
  }
  if (cell.ldpc_max_iterations < kMinLdpcIterations) {
    return kLdpcMaxIterations;
  }
  return kNone;
}

}  // namespace gstack::phy
