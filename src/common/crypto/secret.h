#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "common/rt/rt_path.h"

namespace gstack::crypto {

// Overwrites memory with zeros; the compiler cannot drop the write as dead.
GSTACK_RT void secure_zero(void* data, size_t size) noexcept;

// The run time depends on the length only. Lengths are public: unequal lengths return false at
// once.
[[nodiscard]] GSTACK_RT bool ct_equal(std::span<const uint8_t> a,
                                      std::span<const uint8_t> b) noexcept;

// MAC-I / NAS-MAC check.
[[nodiscard]] GSTACK_RT constexpr bool ct_equal(uint32_t a, uint32_t b) noexcept {
  return (a ^ b) == 0;
}

// Key material. Every copy is zeroed when it dies, also when it was moved from.
template <size_t N>
class SecretBytes {
 public:
  SecretBytes() noexcept = default;
  explicit SecretBytes(std::span<const uint8_t, N> bytes) noexcept {
    std::copy(bytes.begin(), bytes.end(), bytes_.begin());
  }
  SecretBytes(const SecretBytes&) noexcept = default;
  SecretBytes(SecretBytes&&) noexcept = default;
  SecretBytes& operator=(const SecretBytes&) noexcept = default;
  SecretBytes& operator=(SecretBytes&&) noexcept = default;
  ~SecretBytes() { secure_zero(bytes_.data(), N); }

  static constexpr size_t size() noexcept { return N; }
  uint8_t* data() noexcept { return bytes_.data(); }
  const uint8_t* data() const noexcept { return bytes_.data(); }
  std::span<uint8_t, N> bytes() noexcept { return bytes_; }
  std::span<const uint8_t, N> bytes() const noexcept { return bytes_; }

  friend bool operator==(const SecretBytes& a, const SecretBytes& b) noexcept {
    return ct_equal(a.bytes(), b.bytes());
  }

 private:
  alignas(16) std::array<uint8_t, N> bytes_{};
};

using Key128 = SecretBytes<16>;
using Key256 = SecretBytes<32>;

}  // namespace gstack::crypto
