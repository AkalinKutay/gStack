#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

// The constellations of TS 38.211 V17.11.0 5.1.3 (QPSK) to 5.1.6 (256QAM), one axis at a time: bit
// b(2k) of a symbol belongs to the real and b(2k + 1) to the imaginary axis. The first bit of an
// axis is the sign, the others choose one of the levels A, 3A, 5A, ...
namespace gstack::phy {

[[nodiscard]] constexpr bool is_qam_order(uint8_t qam_order) noexcept {
  return qam_order == 2 || qam_order == 4 || qam_order == 6 || qam_order == 8;
}

namespace detail {

inline constexpr size_t kMaxLevels = 8;

// A for Q_m = 2, 4, 6, 8: 1/sqrt(2), 1/sqrt(10), 1/sqrt(42), 1/sqrt(170).
inline constexpr std::array<double, 4> kLevelUnit = {
    0.70710678118654752440, 0.31622776601683793320, 0.15430334996209191026, 0.07669649888473704000};

[[nodiscard]] constexpr double level_unit(uint8_t qam_order) noexcept {
  return kLevelUnit[qam_order / 2U - 1U];
}

// The unit makes the average power 1.
static_assert([] {
  constexpr double kInversePower[4] = {2, 10, 42, 170};
  for (size_t i = 0; i < 4; ++i) {
    const double error = kLevelUnit[i] * kLevelUnit[i] * kInversePower[i] - 1;
    if (error > 1e-15 || error < -1e-15) {
      return false;
    }
  }
  return true;
}());

using LevelTable = std::array<float, kMaxLevels>;

// Levels for Q_m = 2, 4, 6, 8. Index: the bits of the axis after the sign, first one most
// significant; the unused bits above them are ignored, so the table repeats.
inline constexpr std::array<LevelTable, 4> kLevels = [] {
  std::array<LevelTable, 4> tables{};
  for (size_t order = 0; order < tables.size(); ++order) {
    for (size_t index = 0; index < kMaxLevels; ++index) {
      int level = 1;
      for (size_t bit = 0; bit < order; ++bit) {  // from the innermost bracket outwards
        const int sign = (index >> bit & 1) != 0 ? -1 : 1;
        level = (2 << bit) - sign * level;
      }
      tables[order][index] = static_cast<float>(level * kLevelUnit[order]);
    }
  }
  return tables;
}();

}  // namespace detail
}  // namespace gstack::phy
