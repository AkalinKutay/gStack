#include "phy/crc/kernels.h"

namespace gstack::phy::detail::scalar {

uint32_t remainder(const CrcConstants& constants, const uint8_t* data, size_t size) noexcept {
  uint32_t value = 0;
  for (size_t i = 0; i < size; ++i) {
    value = (value << 8) ^ constants.table[(value >> 24) ^ data[i]];
  }
  return value;
}

}  // namespace gstack::phy::detail::scalar
