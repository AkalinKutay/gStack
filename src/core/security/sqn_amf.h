#pragma once

#include "core/security/api.h"

namespace gstack::core::security {

// SQN || AMF, the message of f1 and f1*.
inline std::array<uint8_t, 8> sqn_amf(Sqn sqn, AmfField amf) noexcept {
  GSTACK_ASSERT(sqn >> 48 == 0 && "a SQN has 48 bits");
  const uint64_t value = sqn << 16 | amf;
  std::array<uint8_t, 8> octets{};
  for (size_t i = 0; i < octets.size(); ++i) {
    octets[i] = static_cast<uint8_t>(value >> (56 - 8 * i));
  }
  return octets;
}

}  // namespace gstack::core::security
