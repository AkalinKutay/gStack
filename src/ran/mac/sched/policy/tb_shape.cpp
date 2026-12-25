#include "ran/mac/sched/policy/tb_shape.h"

#include <algorithm>
#include <bit>
#include <cstdlib>
#include <initializer_list>

#include "ran/mac/tables/mcs.h"

namespace gstack::ran {
namespace {

constexpr uint32_t kResPerRbSymbol = 12;
constexpr uint32_t kTbCrcBits = 24;

constexpr uint16_t symbols(std::initializer_list<unsigned> list) noexcept {
  unsigned mask = 0;
  for (const unsigned symbol : list) {
    mask |= 1U << symbol;
  }
  return static_cast<uint16_t>(mask);
}

// MCS without code rate for the modulation, TS 38.214 V17.16.0 Tables 5.1.3.1-1 and -2
constexpr uint8_t reserved_mcs(McsTable table, uint8_t qam_order) noexcept {
  return static_cast<uint8_t>(max_mcs(table) + qam_order / 2);
}
static_assert(mcs_modcod(McsTable::Qam64, reserved_mcs(McsTable::Qam64, 6)).qam_order == 6);
static_assert(mcs_modcod(McsTable::Qam256, reserved_mcs(McsTable::Qam256, 2)).qam_order == 2);

}  // namespace

uint16_t dmrs_symbols(const TimeAlloc& alloc, uint8_t additional_pos) noexcept {
  const int end = alloc.start_symbol + alloc.n_symbols;  // l_d
  GSTACK_ASSERT(end >= 4 && end <= 14 && alloc.start_symbol <= 2 && additional_pos <= 2);
  if (additional_pos == 0 || end <= 7) {
    return symbols({2});
  }
  if (end <= 9) {
    return symbols({2, 7});
  }
  if (end <= 12) {
    return additional_pos == 1 ? symbols({2, 9}) : symbols({2, 6, 9});
  }
  return additional_pos == 1 ? symbols({2, 11}) : symbols({2, 7, 11});
}

uint8_t data_symbols(const TimeAlloc& alloc, uint8_t additional_pos) noexcept {
  return static_cast<uint8_t>(alloc.n_symbols -
                              std::popcount(unsigned{dmrs_symbols(alloc, additional_pos)}));
}

uint16_t prbs_for(const TbsTable& tbs, McsTable table, uint8_t mcs, uint8_t n_data_symbols,
                  uint32_t bytes) noexcept {
  const auto by_prb = tbs.by_prb(table, mcs, n_data_symbols);
  const auto found = std::lower_bound(by_prb.begin(), by_prb.end(), bytes);
  return static_cast<uint16_t>(found - by_prb.begin() + 1);
}

HarqTb make_tb(const TbsTable& tbs, McsTable table, uint8_t mcs, uint8_t n_data_symbols,
               uint16_t n_rb) noexcept {
  const uint32_t bytes = tbs.bytes(table, mcs, n_data_symbols, n_rb);
  const uint8_t base_graph = ldpc_base_graph(8 * bytes, mcs_modcod(table, mcs).code_rate_x10240);
  return {.size_bytes = bytes,
          .ldpc_base_graph = base_graph,
          .n_cb = static_cast<uint8_t>(n_code_blocks(8 * bytes, base_graph)),
          .mcs_table = table,
          .mcs = mcs,
          .n_rb = n_rb,
          .n_data_symbols = n_data_symbols};
}

uint32_t reserved_res(std::span<const phy::ReservedRe> reserved, const TimeAlloc& alloc,
                      RbRange prbs, uint16_t offset_to_carrier) noexcept {
  const unsigned in_pdsch = ((1U << alloc.n_symbols) - 1) << alloc.start_symbol;
  const uint32_t first = uint32_t{prbs.start} + offset_to_carrier;
  uint32_t sum = 0;
  for (const phy::ReservedRe& res : reserved) {
    const uint32_t start = std::max<uint32_t>(first, res.start_crb);
    const uint32_t end = std::min<uint32_t>(first + prbs.n_rb, uint32_t{res.start_crb} + res.n_rb);
    if (start < end) {
      sum += (end - start) * static_cast<uint32_t>(std::popcount(res.symbol_mask & in_pdsch) *
                                                   std::popcount(unsigned{res.re_mask}));
    }
  }
  return sum;
}

bool is_decodable(uint32_t tb_bytes, uint32_t n_res, uint8_t qam_order) noexcept {
  return uint64_t{100} * (8 * tb_bytes + kTbCrcBits) <= uint64_t{95} * n_res * qam_order;
}

std::optional<RepeatShape> repeat_shape(const TbsTable& tbs, const HarqTb& tb, McsTable table,
                                        uint8_t n_data_symbols, uint16_t max_rb) noexcept {
  const ModCod original = mcs_modcod(tb.mcs_table, tb.mcs);
  if (table == tb.mcs_table && n_data_symbols == tb.n_data_symbols && tb.n_rb <= max_rb) {
    return RepeatShape{.mcs = tb.mcs,
                       .qam_order = original.qam_order,
                       .code_rate_x10240 = original.code_rate_x10240,
                       .n_rb = tb.n_rb};
  }
  std::optional<RepeatShape> closest;
  for (uint8_t mcs = 0; mcs <= max_mcs(table); ++mcs) {
    const auto by_prb = tbs.by_prb(table, mcs, n_data_symbols);
    const auto [first, last] = std::equal_range(by_prb.begin(), by_prb.end(), tb.size_bytes);
    const ModCod modcod = mcs_modcod(table, mcs);
    if (first == last ||
        ldpc_base_graph(8 * tb.size_bytes, modcod.code_rate_x10240) != tb.ldpc_base_graph) {
      continue;  // a UE that has missed the TB so far takes the base graph from this MCS
    }
    const auto lowest = static_cast<int>(first - by_prb.begin()) + 1;
    const auto highest = std::min(static_cast<int>(last - by_prb.begin()), int{max_rb});
    if (lowest > highest) {
      continue;
    }
    const int n_rb = std::clamp(int{tb.n_rb}, lowest, highest);
    if (!closest || std::abs(n_rb - tb.n_rb) < std::abs(closest->n_rb - tb.n_rb)) {
      closest = RepeatShape{.mcs = mcs,
                            .qam_order = modcod.qam_order,
                            .code_rate_x10240 = modcod.code_rate_x10240,
                            .n_rb = static_cast<uint16_t>(n_rb)};
    }
  }
  return closest;
}

std::optional<RepeatShape> repeat_without_rate(const HarqTb& tb, McsTable table,
                                               uint8_t n_data_symbols, uint16_t max_rb,
                                               RepeatUse use) noexcept {
  const ModCod original = mcs_modcod(tb.mcs_table, tb.mcs);
  const uint16_t n_rb = std::min(tb.n_rb, max_rb);
  const uint8_t highest_order = table == McsTable::Qam64 ? 6 : 8;
  for (uint8_t order = std::min(original.qam_order, highest_order); order <= highest_order;
       order = static_cast<uint8_t>(order + 2)) {
    const uint32_t n_res = kResPerRbSymbol * n_data_symbols * n_rb;
    if (use == RepeatUse::Alone ? is_decodable(tb.size_bytes, n_res, order)
                                : 2 * n_rb >= tb.n_rb || (use == RepeatUse::Answer && n_rb != 0)) {
      return RepeatShape{.mcs = reserved_mcs(table, order),
                         .qam_order = order,
                         .code_rate_x10240 = original.code_rate_x10240,
                         .n_rb = n_rb};
    }
  }
  return std::nullopt;
}

std::optional<RbRange> place_rbs(const RbMask& free, uint16_t n_rb, const FreqField& field,
                                 uint16_t first) noexcept {
  std::optional<RbRange> best;
  uint16_t best_run = 0;
  for (RbRange run = free.run_from(first); run.n_rb != 0;
       run = free.run_from(size_t{run.start} + run.n_rb)) {
    if (run.n_rb < n_rb || (best && run.n_rb >= best_run)) {
      continue;
    }
    // A shortened field has room for the lowest RIVs only (TS 38.212 V17.13.0 7.3.1.0). The RIV of
    // a length is lowest at one end of the run: TS 38.214 V17.16.0 5.1.2.2.2.
    const auto start = static_cast<uint16_t>(run.start - first);
    for (const uint16_t at : {start, static_cast<uint16_t>(start + run.n_rb - n_rb)}) {
      if (to_riv(field, {at, n_rb})) {
        best = RbRange{at, n_rb};
        best_run = run.n_rb;
        break;
      }
    }
  }
  return best;
}

std::optional<RbRange> place_up_to(const RbMask& free, uint16_t n_rb, const FreqField& field,
                                   uint16_t first) noexcept {
  for (uint16_t n = std::min(n_rb, longest_run(free).n_rb); n != 0; --n) {
    if (const std::optional<RbRange> place = place_rbs(free, n, field, first)) {
      return place;
    }
  }
  return std::nullopt;
}

}  // namespace gstack::ran
