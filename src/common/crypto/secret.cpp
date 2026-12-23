#include "common/crypto/secret.h"

#include <cstring>

namespace gstack::crypto {

void secure_zero(void* data, size_t size) noexcept { ::explicit_bzero(data, size); }

bool ct_equal(std::span<const uint8_t> a, std::span<const uint8_t> b) noexcept {
  if (a.size() != b.size()) {
    return false;
  }
  // volatile: the compiler must not leave the loop at the first difference.
  volatile uint8_t difference = 0;
  for (size_t i = 0; i < a.size(); ++i) {
    difference = static_cast<uint8_t>(difference | (a[i] ^ b[i]));
  }
  return difference == 0;
}

}  // namespace gstack::crypto
