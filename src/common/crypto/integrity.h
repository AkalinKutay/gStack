#pragma once

#include <cstdint>
#include <span>
#include <variant>

#include "common/crypto/secret.h"
#include "common/rt/rt_path.h"

namespace gstack::crypto {

namespace detail {
struct AesKernels;
struct Snow3gKernels;

struct CmacKey {
  SecretBytes<176> round_keys;
  SecretBytes<16> k1;  // subkeys: NIST SP 800-38B, 6.1
  SecretBytes<16> k2;
};
}  // namespace detail

// Algorithm identifiers: TS 33.501 V17.16.0 5.11.1.2.
enum class IntegrityAlgorithm : uint8_t { kNia0 = 0, kNia1 = 1, kNia2 = 2 };

struct MacJob {
  uint32_t count = 0;
  uint8_t bearer = 0;  // as in ICipher
  uint8_t dir = 0;
  std::span<const uint8_t> message;
};

// MAC-I / NAS-MAC as a number: its most significant octet is sent first. Compare with ct_equal().
class IIntegrity {
 public:
  virtual ~IIntegrity() = default;
  GSTACK_RT virtual uint32_t mac(uint32_t count, uint8_t bearer, uint8_t dir,
                                 std::span<const uint8_t> message) const noexcept = 0;
  // Four messages of one key; for NIA2 much faster than four calls of mac().
  GSTACK_RT virtual void mac4(const MacJob (&jobs)[4], uint32_t (&macs)[4]) const noexcept = 0;
};

// The MAC is 0; the receiver does not check it (TS 33.501 D.1).
class Nia0 final : public IIntegrity {
 public:
  GSTACK_RT uint32_t mac(uint32_t count, uint8_t bearer, uint8_t dir,
                         std::span<const uint8_t> message) const noexcept override;
  GSTACK_RT void mac4(const MacJob (&jobs)[4], uint32_t (&macs)[4]) const noexcept override;
};

// SNOW 3G; the remark on Nea1 applies.
class Nia1 final : public IIntegrity {
 public:
  explicit Nia1(const Key128& key) noexcept;
  Nia1(const Key128& key, const detail::Snow3gKernels& kernels) noexcept;
  GSTACK_RT uint32_t mac(uint32_t count, uint8_t bearer, uint8_t dir,
                         std::span<const uint8_t> message) const noexcept override;
  GSTACK_RT void mac4(const MacJob (&jobs)[4], uint32_t (&macs)[4]) const noexcept override;

 private:
  Key128 key_;
  const detail::Snow3gKernels* kernels_;
};

// AES-128-CMAC.
class Nia2 final : public IIntegrity {
 public:
  explicit Nia2(const Key128& key) noexcept;
  Nia2(const Key128& key, const detail::AesKernels& kernels) noexcept;
  GSTACK_RT uint32_t mac(uint32_t count, uint8_t bearer, uint8_t dir,
                         std::span<const uint8_t> message) const noexcept override;
  GSTACK_RT void mac4(const MacJob (&jobs)[4], uint32_t (&macs)[4]) const noexcept override;

 private:
  detail::CmacKey key_;
  const detail::AesKernels* kernels_;
};

// See AnyCipher.
using AnyIntegrity = std::variant<Nia0, Nia1, Nia2>;
AnyIntegrity make_integrity(IntegrityAlgorithm algorithm, const Key128& key) noexcept;

}  // namespace gstack::crypto
