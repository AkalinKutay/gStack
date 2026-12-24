#include "ran/mac/tables/slot_timing.h"

#include <algorithm>

namespace gstack::ran {
namespace {

// Times in T_c = 1 / (480 kHz * 4096) at 30 kHz, TS 38.211 V17.11.0 4.1, 5.3.1. The first symbol of
// every slot has the longer cyclic prefix.
constexpr int32_t kKappa = 64;
constexpr int32_t kSymbol = (2048 + 144) * kKappa / 2;
constexpr int32_t kFirstSymbolExtra = 16 * kKappa;
constexpr int32_t kSymbols = 14;
constexpr int32_t kSlot = kSymbols * kSymbol + kFirstSymbolExtra;
static_assert(kSlot == 480'000 * 4096 / 2000);

// UE processing capability 1 at 30 kHz, TS 38.214 V17.16.0 Tables 5.3-1 (with additional DMRS) and
// 6.4-1.
constexpr int32_t kN1 = 13;
constexpr int32_t kN2 = 12;
// One symbol more if the PUCCH or PUSCH overlaps another one in its slot (TS 38.213
// V17.14.0 9.2.5). The scheduler puts CSI, SR, HARQ-ACK and PUSCH into the same slot, so the tables
// always allow it.
constexpr int32_t kMultiplexing = 1;
constexpr int32_t kHalfMillisecond = 480'000 * 4096 / 2000;

constexpr int32_t kPdcchSymbols = 2;  // at most, from symbol 0 on (2.2)

// Start of a symbol and end of a symbol from the start of the slot.
constexpr int32_t start_of(int32_t symbol) noexcept {
  return symbol == 0 ? 0 : kFirstSymbolExtra + symbol * kSymbol;
}
constexpr int32_t end_of(int32_t symbol) noexcept { return start_of(symbol + 1); }

// TS 38.213 V17.14.0 11.1: DL symbols come first in a slot, UL symbols last.
int32_t dl_symbols(const phy::TddPattern& tdd, int32_t slot) noexcept {
  const int32_t s = slot % tdd.period_slots;
  return s < tdd.dl_slots ? kSymbols : s == tdd.dl_slots ? tdd.dl_symbols : 0;
}
int32_t ul_symbols(const phy::TddPattern& tdd, int32_t slot) noexcept {
  const int32_t from_end = tdd.period_slots - 1 - slot % tdd.period_slots;
  return from_end < tdd.ul_slots ? kSymbols : from_end == tdd.ul_slots ? tdd.ul_symbols : 0;
}

// Whether the pattern repeats in every frame and the DL and UL parts do not overlap.
bool is_valid(const phy::TddPattern& tdd) noexcept {
  if (tdd.period_slots == 0 || kSlotsPerFrame % tdd.period_slots != 0 ||
      tdd.dl_symbols >= kSymbols || tdd.ul_symbols >= kSymbols) {
    return false;
  }
  return kSymbols * (tdd.dl_slots + tdd.ul_slots) + tdd.dl_symbols + tdd.ul_symbols <=
         kSymbols * tdd.period_slots;
}

class Maker {
 public:
  explicit Maker(const CellConfig& cell) noexcept
      : cell_(cell),
        tdd_(cell.phy.tdd),
        n_ta_offset_(static_cast<int32_t>(cell.phy.n_ta_offset_tc)) {}

  DlSlotTiming dl_slot(int32_t slot) const noexcept {
    DlSlotTiming timing{};
    timing.pdsch_row = longest_pdsch(slot);
    if (timing.pdsch_row != kNoRow) {
      const TimeAlloc& pdsch = cell_.pdsch_alloc[timing.pdsch_row];
      const int32_t last = pdsch.start_symbol + pdsch.n_symbols - 1;
      for (uint8_t k1 = 1; k1 <= kMaxK1; ++k1) {
        // The UL resource may start with the slot. TS 38.213 9.2.5 and, for Msg4, 8.4.
        // d_1,1 for a PDSCH that ends before symbol 7 changes nothing: the next slot is too early
        // without it and the one after that late enough with it.
        const int32_t time = ul_symbols(tdd_, slot + k1) == kSymbols ? time_to(last, k1, 0) : 0;
        if (time >= (kN1 + kMultiplexing) * kSymbol) {
          timing.k1_values.push_back(k1);
        }
        if (time >= kN1 * kSymbol + kHalfMillisecond) {
          timing.k1_values_msg4.push_back(k1);
        }
      }
      // TS 38.213 V17.14.0 8.3
      add_pusch_rows(slot, last, kMsg3Delta, (kN1 + kN2) * kSymbol + kHalfMillisecond,
                     timing.msg3_rows);
    }
    if (dl_symbols(tdd_, slot) >= kPdcchSymbols) {
      // TS 38.214 V17.16.0 6.4; d_2,1 = 1: data may be in the first symbol
      add_pusch_rows(slot, kPdcchSymbols - 1, 0, (kN2 + 1 + kMultiplexing) * kSymbol,
                     timing.pusch_rows);
    }
    return timing;
  }

 private:
  // From the end of a DL symbol to the start of a UL symbol some slots later, as the UE sees it.
  int32_t time_to(int32_t from_symbol, int32_t slots, int32_t to_symbol) const noexcept {
    return slots * kSlot + start_of(to_symbol) - n_ta_offset_ - end_of(from_symbol);
  }

  uint8_t longest_pdsch(int32_t slot) const noexcept {
    uint8_t longest = kNoRow;
    int32_t n_symbols = 0;
    for (size_t row = 0; row < cell_.pdsch_alloc.size(); ++row) {
      const TimeAlloc& alloc = cell_.pdsch_alloc[row];
      if (alloc.start_symbol + alloc.n_symbols <= dl_symbols(tdd_, slot) &&
          alloc.n_symbols > n_symbols) {
        longest = static_cast<uint8_t>(row);
        n_symbols = alloc.n_symbols;
      }
    }
    return longest;
  }

  void add_pusch_rows(int32_t slot, int32_t from_symbol, int32_t delta, int32_t needed,
                      StaticVector<uint8_t, 8>& rows) const noexcept {
    for (size_t row = 0; row < cell_.pusch_alloc.size(); ++row) {
      const TimeAlloc& alloc = cell_.pusch_alloc[row];
      const int32_t slots = alloc.k + delta;
      if (alloc.start_symbol >= kSymbols - ul_symbols(tdd_, slot + slots) &&
          alloc.start_symbol + alloc.n_symbols <= kSymbols &&
          time_to(from_symbol, slots, alloc.start_symbol) >= needed) {
        rows.push_back(static_cast<uint8_t>(row));
      }
    }
  }

  const CellConfig& cell_;
  const phy::TddPattern& tdd_;
  int32_t n_ta_offset_;
};

// Gives every DL slot the first UL slot that is late enough and has not got its share yet, not
// before the one of the DL slot before it. false: a DL slot finds none, or the last one of a period
// overtakes the first one of the next. slot_timing_test tries all patterns: only those where no DL
// slot has a K1 fail.
bool share_out_k1(SlotTiming& timing) noexcept {
  const int32_t period = timing.period_slots;
  const auto index = [period](int32_t slot) { return static_cast<size_t>(slot % period); };
  std::array<bool, kSlotsPerFrame> usable{};
  int32_t n_dl = 0;
  for (int32_t slot = 0; slot < period; ++slot) {
    const auto& values = timing.dl[index(slot)].k1_values;
    n_dl += values.empty() ? 0 : 1;
    for (const uint8_t k1 : values) {
      usable[index(slot + k1)] = true;
    }
  }
  if (n_dl == 0) {
    return false;
  }
  const auto n_ul = static_cast<int32_t>(std::count(usable.begin(), usable.end(), true));
  const int32_t share = (n_dl + n_ul - 1) / n_ul;

  std::array<int32_t, kSlotsPerFrame> load{};
  int32_t first = -1;
  int32_t last = 0;
  for (int32_t slot = 0; slot < period; ++slot) {
    DlSlotTiming& dl = timing.dl[index(slot)];
    for (const uint8_t k1 : dl.k1_values) {
      int32_t& used = load[index(slot + k1)];
      if (slot + k1 >= last && used < share) {
        dl.k1 = k1;
        last = slot + k1;
        first = first < 0 ? last : first;
        ++used;
        break;
      }
    }
    if (dl.k1 == 0 && !dl.k1_values.empty()) {
      return false;
    }
  }
  return last <= first + period;
}

// k* = (u + j * period - last_grant_lead) - (L + 1) for the first j that leaves L1 two slots.
UlSlotTiming ul_slot(const SlotTiming& timing, const CellConfig& cell, int32_t slot) noexcept {
  const int32_t period = timing.period_slots;
  int32_t lead = 0;
  for (int32_t dl = 0; dl < period; ++dl) {
    for (const uint8_t row : timing.dl[static_cast<size_t>(dl)].pusch_rows) {
      const int32_t k2 = cell.pusch_alloc[row].k;
      if ((dl + k2) % period == slot && (lead == 0 || k2 < lead)) {
        lead = k2;
      }
    }
  }
  if (lead == 0) {
    return {0, 0};
  }
  int32_t due = period - lead - (cell.phy.dl_lead_slots + 1);
  while (due < 2) {  // phy.md 6.4
    due += period;
  }
  return {static_cast<uint8_t>(lead), static_cast<uint8_t>(due)};
}

}  // namespace

Result<SlotTiming> make_slot_timing(const CellConfig& cell) {
  if (!is_valid(cell.phy.tdd)) {
    return Error{Errc::invalid_argument, "TDD pattern: not one that repeats in every frame"};
  }
  SlotTiming timing{};
  timing.period_slots = cell.phy.tdd.period_slots;
  const Maker maker(cell);
  for (int32_t slot = 0; slot < timing.period_slots; ++slot) {
    timing.dl[static_cast<size_t>(slot)] = maker.dl_slot(slot);
  }
  if (!share_out_k1(timing)) {
    return Error{Errc::invalid_argument, "TDD pattern: no order of the HARQ feedback"};
  }
  bool granted = false;
  for (int32_t slot = 0; slot < timing.period_slots; ++slot) {
    const UlSlotTiming ul = ul_slot(timing, cell, slot);
    timing.ul[static_cast<size_t>(slot)] = ul;
    granted = granted || ul.last_grant_lead != 0;
  }
  if (!granted) {
    return Error{Errc::invalid_argument, "TDD pattern: no slot for a PUSCH grant"};
  }
  return timing;
}

}  // namespace gstack::ran
