#include <cstdlib>

#include "phy/polar/short_block_kernels.h"

namespace gstack::phy::detail {
namespace {

ShortBlockPeak find_peak(const ShortBlockInput& input, uint32_t n_masks,
                         uint32_t n_walsh) noexcept {
  ShortBlockPeak peak{.value = 0, .mask = 0, .walsh = 0};
  for (uint32_t mask = 0; mask < n_masks; ++mask) {
    std::array<int32_t, 32> values{};
    for (size_t i = 0; i < 32; ++i) {
      values[i] = input.llr[i] * kShortBlockSigns[mask][i];
    }
    for (size_t distance = 16; distance != 0; distance /= 2) {
      for (size_t i = 0; i < 32; ++i) {
        if ((i & distance) == 0) {
          const int32_t a = values[i];
          const int32_t b = values[i + distance];
          values[i] = a + b;
          values[i + distance] = a - b;
        }
      }
    }
    for (uint32_t walsh = 0; walsh < n_walsh; ++walsh) {
      if (std::abs(values[walsh]) > std::abs(peak.value)) {
        peak = {.value = values[walsh], .mask = mask, .walsh = walsh};
      }
    }
  }
  return peak;
}

}  // namespace

namespace scalar {
const ShortBlockKernels kShortBlock{"scalar", find_peak};
}  // namespace scalar

}  // namespace gstack::phy::detail
