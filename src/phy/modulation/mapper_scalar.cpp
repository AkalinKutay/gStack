#include "phy/modulation/mapper_kernels.h"

namespace gstack::phy::detail::scalar {
namespace {

// Bits b(0) ... b(7) of a byte, b(0) most significant, as b(0) b(2) b(4) b(6) b(1) b(3) b(5) b(7).
constexpr std::array<uint8_t, 256> kAxes = [] {
  std::array<uint8_t, 256> table{};
  for (uint32_t byte = 0; byte < table.size(); ++byte) {
    uint32_t axes = 0;
    for (uint32_t i = 0; i < 8; ++i) {
      const uint32_t bit = byte >> (7 - i) & 1;
      axes |= bit << (7 - (i / 2 + i % 2 * 4));
    }
    table[byte] = static_cast<uint8_t>(axes);
  }
  return table;
}();

void map(uint8_t qam_order, const LevelTable& levels, const uint8_t* bits, size_t first,
         cf32* symbols, size_t n) noexcept {
  const uint32_t unused = 4 - qam_order / 2U;  // low bits of an axis that this order does not have
  // Signed levels: bit 3 of the index is the sign.
  std::array<float, 2 * kMaxLevels> axis{};
  for (size_t i = 0; i < axis.size(); ++i) {
    const float level = levels[(i % kMaxLevels) >> unused];
    axis[i] = i >= kMaxLevels ? -level : level;
  }
  const auto label_mask = static_cast<uint8_t>(0xFF00U >> qam_order);
  size_t position = first * qam_order;
  for (size_t i = 0; i < n; ++i, position += qam_order) {
    const uint8_t* byte = bits + position / 8;
    const uint32_t offset = position % 8;
    uint32_t label = uint32_t{byte[0]} << offset;
    if (offset + qam_order > 8) {
      label |= uint32_t{byte[1]} >> (8 - offset);
    }
    const uint32_t axes = kAxes[label & label_mask];
    symbols[i] = {axis[axes >> 4], axis[axes & 0xF]};
  }
}

}  // namespace

constexpr MapperKernels kMapper{"scalar", map};

}  // namespace gstack::phy::detail::scalar
