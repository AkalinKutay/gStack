#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

#include "common/rt/rt_path.h"
#include "common/time/slot_point.h"
#include "phy/api/l1.h"
#include "phy/api/messages.h"
#include "phy/common/resource_grid.h"
#include "phy/downlink/csi_rs.h"
#include "phy/downlink/pdcch.h"
#include "phy/downlink/pdsch.h"
#include "phy/downlink/ssb.h"
#include "phy/ofdm/ofdm_tables.h"
#include "phy/uplink/prach_tables.h"

namespace gstack::phy {

// Symbols [first, first + count) of a slot as a set mask; what lies behind the slot is left out.
GSTACK_RT constexpr uint16_t symbol_range(uint32_t first, uint32_t count) noexcept {
  constexpr uint32_t kAll = (1U << kSymbolsPerSlot) - 1;
  const uint32_t end = first + count;
  const uint32_t below_end = end < kSymbolsPerSlot ? (1U << end) - 1 : kAll;
  const uint32_t below_first = first < kSymbolsPerSlot ? (1U << first) - 1 : kAll;
  return static_cast<uint16_t>(below_end & ~below_first);
}

// The count of a slot, see slot_point(), that is less than half a period away from another one.
GSTACK_RT constexpr int64_t slot_count_near(SlotPoint slot, int64_t other) noexcept {
  return other + slot_distance(slot, slot_point(other));
}

// The direction of every symbol in the slots of a frame, TS 38.213 V17.14.0 11.1. Index:
// SlotPoint::slot; bit l: symbol l.
struct TddSymbols {
  std::array<uint16_t, kSlotsPerFrame> dl{}, ul{};
};
// Whether the pattern fits its period, repeats with the frame and has DL symbols.
[[nodiscard]] bool is_valid(const TddPattern& tdd) noexcept;
[[nodiscard]] TddSymbols tdd_symbols(const TddPattern& tdd) noexcept;

// Symbols of the SS/PBCH blocks in SsbEncoder::blocks(slot).
[[nodiscard]] GSTACK_RT uint16_t ssb_symbols(uint8_t blocks) noexcept;
// Symbols of the periodic CSI-RS that are sent in this slot.
[[nodiscard]] GSTACK_RT uint16_t periodic_csi_rs_symbols(const ConfigRequest& cell,
                                                         SlotPoint slot) noexcept;

// All that one ConfigRequest gives the threads of CpuL1. It does not change once it is built, so
// they share it without a lock.
struct CellContext {
  // Not for a cell in which find_invalid_field() finds something.
  explicit CellContext(const ConfigRequest& cell) noexcept;

  ConfigRequest config;
  uint32_t slot_samples;  // per antenna
  uint32_t dl_budget_us;  // L1::dl_budget_us()
  TddSymbols symbols;

  SsbEncoder ssb;
  PdcchEncoder pdcch;
  PdschEncoder pdsch;
  CsiRsGenerator csi_rs;
  OfdmTxTables tx;

  OfdmRxTables rx;
  PrachTables prach;
};

// Position of the first field in ConfigRequest, from 1, that is beyond the limits of open() or that
// contradicts the standard or another field (phy.md 1.3, 6.3 to 6.5); 0: the cell can be built.
[[nodiscard]] uint32_t find_invalid_field(const ConfigRequest& cell,
                                          const L1Options& limits) noexcept;

// The places for the cell in use and the next one. l1-dl builds; the other threads get the address
// with the Config that goes through their rings.
class CellContexts {
 public:
  // Builds the cell in the place that nobody uses. cell: find_invalid_field() is 0.
  const CellContext& build(const ConfigRequest& cell) noexcept {
    return places_[1 - used_].emplace(cell);
  }
  // Every thread has changed to the cell that was built last; nobody uses the one before any more.
  void commit() noexcept { used_ = 1 - used_; }

 private:
  std::array<std::optional<CellContext>, 2> places_;
  size_t used_ = 0;
};

}  // namespace gstack::phy
