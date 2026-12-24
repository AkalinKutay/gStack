#include "ran/mac/dci/dci_sizes.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>

#include "ran/mac/dci/field_widths.h"

namespace gstack::ran {
namespace {

namespace fw = field_widths;

constexpr uint16_t kMaxBwpRb = 275;  // maxNrofPhysicalResourceBlocks, TS 38.331 V17.18.0 6.4

// Without the frequency domain resource assignment
constexpr uint16_t kRest00 = fw::kIdentifier + fw::kFallbackTimeAlloc + fw::kHoppingFlag +
                             fw::kMcs + fw::kNdi + fw::kRv + fw::kHarqId + fw::kTpc;
constexpr uint16_t kRest10 = fw::kIdentifier + fw::kFallbackTimeAlloc + fw::kVrbMapping + fw::kMcs +
                             fw::kNdi + fw::kRv + fw::kHarqId + fw::kDai + fw::kTpc +
                             fw::kPucchResource + fw::kFallbackHarqTiming;
// Without the fields whose widths are in the layout
constexpr uint16_t kRest01 = fw::kIdentifier + fw::kMcs + fw::kNdi + fw::kRv + fw::kHarqId +
                             fw::kDai + fw::kTpc + fw::kSrsRequest + fw::kDmrsInit +
                             fw::kUlSchIndicator;
constexpr uint16_t kRest11 = fw::kIdentifier + fw::kMcs + fw::kNdi + fw::kRv + fw::kHarqId +
                             fw::kDai + fw::kTpc + fw::kPucchResource + fw::kSrsRequest +
                             fw::kDmrsInit;

// ceil(log2(n)), n >= 1: the width of a field with n values
constexpr uint8_t width_of(size_t n) noexcept {
  return static_cast<uint8_t>(std::bit_width(n - 1));
}

constexpr uint32_t riv_count(uint32_t n_units) noexcept { return n_units * (n_units + 1) / 2; }

constexpr FreqField freq_field(uint16_t n_rb) noexcept {
  return {.n_units = n_rb, .rbs_per_unit = 1, .bits = width_of(riv_count(n_rb))};
}

// 1_0 sets the size: 0_0 is padded up to it, or loses the most significant bits of its RIV.
FallbackDci fallback_dci(uint16_t dl_n_rb, uint16_t ul_n_rb) noexcept {
  FallbackDci dci{.payload_bits = 0, .dl = freq_field(dl_n_rb), .ul = freq_field(ul_n_rb)};
  dci.payload_bits = static_cast<uint16_t>(kRest10 + dci.dl.bits);
  const int excess = kRest00 + dci.ul.bits - dci.payload_bits;
  if (excess > 0) {
    dci.ul.bits = static_cast<uint8_t>(dci.ul.bits - excess);
  }
  return dci;
}

bool valid_bandwidths(const CellConfig& cell) noexcept {
  const auto valid = [](uint16_t n_rb) { return n_rb >= 1 && n_rb <= kMaxBwpRb; };
  return valid(cell.coreset0_n_rb) && valid(cell.phy.carrier_n_rb);
}

bool valid_dmrs_type(uint8_t type) noexcept {
  return type == phy::kDmrsType1 || type == phy::kDmrsType2;
}

size_t distinct(std::array<uint16_t, 4> sizes) noexcept {
  std::sort(sizes.begin(), sizes.end());
  return static_cast<size_t>(std::unique(sizes.begin(), sizes.end()) - sizes.begin());
}

}  // namespace

std::optional<uint32_t> to_riv(const FreqField& field, RbRange range) noexcept {
  const uint32_t n = field.n_units, k = field.rbs_per_unit;
  const uint32_t start = range.start / k, length = range.n_rb / k;
  if (range.start % k != 0 || range.n_rb % k != 0 || length == 0 || start + length > n) {
    return std::nullopt;
  }
  const uint32_t riv =
      length - 1 <= n / 2 ? n * (length - 1) + start : n * (n - length + 1) + (n - 1 - start);
  if (riv >> field.bits != 0) {
    return std::nullopt;
  }
  return riv;
}

std::optional<RbRange> from_riv(const FreqField& field, uint32_t riv) noexcept {
  const uint32_t n = field.n_units, k = field.rbs_per_unit;
  if (riv >= riv_count(n) || riv >> field.bits != 0) {
    return std::nullopt;
  }
  uint32_t length = riv / n + 1, start = riv % n;
  if (start + length > n) {  // the second branch of the definition
    length = n - length + 2;
    start = n - 1 - start;
  }
  return RbRange{static_cast<uint16_t>(start * k), static_cast<uint16_t>(length * k)};
}

Result<FallbackDci> css_fallback_dci(const CellConfig& cell) noexcept {
  if (!valid_bandwidths(cell)) {
    return Error{Errc::invalid_argument, {}};
  }
  return fallback_dci(cell.coreset0_n_rb, cell.phy.carrier_n_rb);  // step 0
}

Result<DciSizes> dci_sizes(const CellConfig& cell, const UeL2Config& ue,
                           bool fallback_in_uss) noexcept {
  if (!valid_bandwidths(cell) || !valid_dmrs_type(ue.pdsch.dmrs_type) ||
      !valid_dmrs_type(ue.pusch.dmrs_type) || ue.pdsch.alloc.empty() || ue.pusch.alloc.empty() ||
      ue.pucch.dl_data_to_ul_ack.empty()) {
    return Error{Errc::invalid_argument, {}};
  }
  const uint16_t bwp_n_rb = cell.phy.carrier_n_rb;

  DciSizes sizes{
      .css = fallback_dci(cell.coreset0_n_rb, bwp_n_rb),  // step 0
      .uss = std::nullopt,
      .dci_0_1 = {.payload_bits = 0,
                  .freq = freq_field(bwp_n_rb),
                  .time_alloc_bits = width_of(ue.pusch.alloc.size()),
                  // Tables 7.3.1.1.2-8 and -16
                  .antenna_ports_bits =
                      static_cast<uint8_t>(ue.pusch.dmrs_type == phy::kDmrsType1 ? 3 : 4)},
      .dci_1_1 = {.payload_bits = 0,
                  .freq = freq_field(bwp_n_rb),
                  .time_alloc_bits = width_of(ue.pdsch.alloc.size()),
                  .harq_timing_bits = width_of(ue.pucch.dl_data_to_ul_ack.size()),
                  // Tables 7.3.1.2.2-1 and -3
                  .antenna_ports_bits =
                      static_cast<uint8_t>(ue.pdsch.dmrs_type == phy::kDmrsType1 ? 4 : 5)}};
  Dci01Layout& ul = sizes.dci_0_1;
  Dci11Layout& dl = sizes.dci_1_1;
  const auto bits_0_1 =
      static_cast<uint16_t>(kRest01 + ul.freq.bits + ul.time_alloc_bits + ul.antenna_ports_bits);
  const auto bits_1_1 = static_cast<uint16_t>(kRest11 + dl.freq.bits + dl.time_alloc_bits +
                                              dl.harq_timing_bits + dl.antenna_ports_bits);
  ul.payload_bits = bits_0_1;
  dl.payload_bits = bits_1_1;
  if (!fallback_in_uss) {
    return sizes;  // one size of the common search spaces, 0_1 and 1_1
  }

  // Step 1. Both BWPs are equal, so 1_0 is the longer format and nothing is cut off.
  FallbackDci uss = fallback_dci(bwp_n_rb, bwp_n_rb);
  // Step 2
  ul.payload_bits = static_cast<uint16_t>(bits_0_1 + (bits_0_1 == uss.payload_bits ? 1 : 0));
  dl.payload_bits = static_cast<uint16_t>(bits_1_1 + (bits_1_1 == uss.payload_bits ? 1 : 0));
  // Step 3. All of these formats come with the C-RNTI, so its limit of 3 decides, not the 4 of all.
  if (distinct({sizes.css.payload_bits, uss.payload_bits, ul.payload_bits, dl.payload_bits}) > 3) {
    // Step 4A. The initial UL BWP is the active one, so only 1_0 gets another RIV. That leaves 3
    // sizes. 0_1 and 1_1 still differ from uss: before this step all 4 sizes were different, and a
    // format that loses its bit of padding goes back to the size of step 1, not to that of css.
    ul.payload_bits = bits_0_1;
    dl.payload_bits = bits_1_1;
    uss = sizes.css;
    // K is the largest of {1, 2, 4, 8} up to N_active / N_initial, TS 38.214 V17.16.0 5.1.2.2.2.
    const auto ratio = static_cast<unsigned>(bwp_n_rb / cell.coreset0_n_rb);
    uss.dl.rbs_per_unit = static_cast<uint8_t>(std::clamp(std::bit_floor(ratio), 1U, 8U));
  }
  sizes.uss = uss;
  return sizes;
}

}  // namespace gstack::ran
