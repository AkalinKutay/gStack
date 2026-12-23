#pragma once

#include <array>
#include <cstdint>
#include <string_view>

#include "core/types.h"

namespace gstack::core::fakes {

// Keyed hash without any cryptographic strength: the fakes need values that depend on all their
// inputs, are the same in every run and cannot be mistaken for the real algorithms.
class ToyHash {
 public:
  explicit ToyHash(std::string_view label) { add(label); }

  ToyHash& add(BytesView bytes) {
    add_number(bytes.size());
    for (const uint8_t byte : bytes) {
      mix(byte);
    }
    return *this;
  }
  ToyHash& add(std::string_view text) {
    add_number(text.size());
    for (const char c : text) {
      mix(static_cast<uint8_t>(c));
    }
    return *this;
  }
  template <size_t N>
  ToyHash& add(const crypto::SecretBytes<N>& secret) {
    return add(BytesView(secret.bytes()));
  }
  ToyHash& add_number(uint64_t value) {
    for (int shift = 0; shift < 64; shift += 8) {
      mix(static_cast<uint8_t>(value >> shift));
    }
    return *this;
  }

  // Octet i of an endless stream.
  uint8_t octet(size_t i) const { return static_cast<uint8_t>(block(i / 8) >> (i % 8 * 8)); }
  template <size_t N>
  std::array<uint8_t, N> digest() const {
    std::array<uint8_t, N> out{};
    for (size_t i = 0; i < N; ++i) {
      out[i] = octet(i);
    }
    return out;
  }

  template <size_t N>
  crypto::SecretBytes<N> secret() const {
    return crypto::SecretBytes<N>(std::span<const uint8_t, N>(digest<N>()));
  }

 private:
  // FNV-1a
  void mix(uint8_t byte) { state_ = (state_ ^ byte) * 0x100000001B3; }
  // Finalizer of SplitMix64
  uint64_t block(uint64_t index) const {
    uint64_t z = state_ + (index + 1) * 0x9E3779B97F4A7C15;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EB;
    return z ^ (z >> 31);
  }

  uint64_t state_ = 0xCBF29CE484222325;
};

}  // namespace gstack::core::fakes
