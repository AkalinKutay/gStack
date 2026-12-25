#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <variant>

#include "common/crypto/secret.h"

namespace gstack::ran::ngap {

inline void wipe(std::array<uint8_t, 32>& key) noexcept {
  crypto::secure_zero(key.data(), key.size());
}
inline void wipe(std::optional<std::array<uint8_t, 32>>& key) noexcept {
  if (key) wipe(*key);
}

// Of a message for or from RRC, or of one from the AMF. Whoever holds a copy of K_gNB wipes it when
// it is done with it (ran-protocols.md 10.4); most messages have none.
template <class Message>
void wipe_k_gnb(Message& message) noexcept {
  if constexpr (requires { message.k_gnb; }) {
    wipe(message.k_gnb);
  } else if constexpr (requires { message.request; }) {
    wipe_k_gnb(message.request);
  }
}
template <class... Messages>
void wipe_k_gnb(std::variant<Messages...>& message) {
  std::visit([](auto& one) { wipe_k_gnb(one); }, message);
}

}  // namespace gstack::ran::ngap
