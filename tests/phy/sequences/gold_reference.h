#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace gstack::phy {

// c(start), ..., c(start + length - 1), one bit per byte: the recurrences of TS 38.211
// V17.11.0 5.2.1 written out bit by bit.
inline std::vector<uint8_t> gold_reference(uint32_t c_init, size_t start, size_t length) {
  std::vector<uint8_t> x1(1600 + start + length + 31);
  std::vector<uint8_t> x2(x1.size());
  x1[0] = 1;
  for (size_t i = 0; i < 31; ++i) {
    x2[i] = static_cast<uint8_t>(c_init >> i & 1);
  }
  for (size_t n = 0; n + 31 < x1.size(); ++n) {
    x1[n + 31] = x1[n + 3] ^ x1[n];
    x2[n + 31] = x2[n + 3] ^ x2[n + 2] ^ x2[n + 1] ^ x2[n];
  }
  std::vector<uint8_t> c(length);
  for (size_t n = 0; n < length; ++n) {
    c[n] = x1[n + start + 1600] ^ x2[n + start + 1600];
  }
  return c;
}

}  // namespace gstack::phy
