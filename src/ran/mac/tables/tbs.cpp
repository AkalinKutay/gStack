#include "ran/mac/tables/tbs.h"

#include <algorithm>
#include <bit>
#include <iterator>

namespace gstack::ran {
namespace {

// N_info is held as N_info * 10240, which is a whole number.
constexpr uint64_t kScale = 10240;

constexpr uint64_t divide_up(uint64_t value, uint64_t by) noexcept { return (value + by - 1) / by; }

// floor(log2(value)) of a scaled value of at least 1.
constexpr int floor_log2(uint64_t scaled) noexcept {
  return 63 - std::countl_zero(scaled / kScale);
}

// 5.1.3.2, step 3
uint32_t small_block(uint64_t scaled_info) noexcept {
  const int n = std::max(3, floor_log2(scaled_info) - 6);
  const uint64_t quantized = std::max<uint64_t>(24, scaled_info / (kScale << n) << n);
  return *std::lower_bound(std::begin(ts38214::kBlockSizes), std::end(ts38214::kBlockSizes),
                           quantized);
}

// 5.1.3.2, step 4
uint32_t large_block(uint64_t scaled_info, uint32_t code_rate_x10240) noexcept {
  const uint64_t scaled = scaled_info - 24 * kScale;
  const int n = floor_log2(scaled) - 5;
  // Ties go up.
  const uint64_t rounded = (scaled + (kScale << n) / 2) / (kScale << n) << n;
  const uint64_t with_crc = std::max<uint64_t>(3840, rounded) + 24;

  uint64_t blocks = 1;
  if (4 * uint64_t{code_rate_x10240} <= kScale) {
    blocks = divide_up(with_crc, 3816);
  } else if (with_crc > 8424 + 24) {
    blocks = divide_up(with_crc, 8424);
  }
  return static_cast<uint32_t>(8 * blocks * divide_up(with_crc, 8 * blocks) - 24);
}

}  // namespace

uint32_t tbs(uint32_t data_re_per_prb, uint32_t n_prb, ModCod modcod, uint32_t n_layers) noexcept {
  GSTACK_ASSERT(data_re_per_prb != 0 && n_prb != 0 && modcod.code_rate_x10240 != 0 &&
                n_layers != 0);
  const uint64_t n_re = uint64_t{std::min(156U, data_re_per_prb)} * n_prb;
  const uint64_t scaled_info = n_re * modcod.code_rate_x10240 * modcod.qam_order * n_layers;
  return scaled_info <= 3824 * kScale ? small_block(scaled_info)
                                      : large_block(scaled_info, modcod.code_rate_x10240);
}

uint32_t tbs_lbrm(uint32_t n_prb, uint32_t n_layers, uint8_t qam_order) noexcept {
  // TS 38.212 V17.13.0 Table 5.4.2.1-1
  constexpr std::array<uint32_t, 6> kUpTo = {32, 66, 107, 135, 162, 217};
  const auto* const size = std::lower_bound(kUpTo.begin(), kUpTo.end(), n_prb);
  return tbs(156, size == kUpTo.end() ? 273 : *size, {qam_order, 9480}, n_layers);
}

uint8_t ldpc_base_graph(uint32_t tbs_bits, uint32_t code_rate_x10240) noexcept {
  const uint64_t rate = code_rate_x10240;
  const bool second =
      tbs_bits <= 292 || (tbs_bits <= 3824 && 100 * rate <= 67 * kScale) || 4 * rate <= kScale;
  return second ? 2 : 1;
}

uint32_t n_code_blocks(uint32_t tbs_bits, uint8_t base_graph) noexcept {
  const uint32_t largest = base_graph == 1 ? 8448 : 3840;  // K_cb
  const uint32_t with_crc = tbs_bits + (tbs_bits > 3824 ? 24 : 16);
  return with_crc <= largest ? 1 : static_cast<uint32_t>(divide_up(with_crc, largest - 24));
}

TbsTable::TbsTable() noexcept {
  for (const McsTable table : {McsTable::Qam64, McsTable::Qam256}) {
    for (uint8_t mcs = 0; mcs <= max_mcs(table); ++mcs) {
      for (uint32_t symbols = 1; symbols <= kMaxDataSymbols; ++symbols) {
        for (uint32_t n_prb = 1; n_prb <= kMaxCarrierPrb; ++n_prb) {
          bytes_[static_cast<size_t>(table)][mcs][symbols - 1][n_prb - 1] =
              static_cast<uint16_t>(tbs(12 * symbols, n_prb, mcs_modcod(table, mcs)) / 8);
        }
      }
    }
  }
}

}  // namespace gstack::ran
