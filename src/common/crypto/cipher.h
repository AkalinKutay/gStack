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
}  // namespace detail

// Algorithm identifiers: TS 33.501 V17.16.0 5.11.1.1.
enum class CipherAlgorithm : uint8_t { kNea0 = 0, kNea1 = 1, kNea2 = 2 };

// Encrypts or decrypts in place. bearer: radio bearer identity - 1, or the NAS connection
// identifier, < 32; dir: 0 uplink, 1 downlink (TS 33.501 D.2.1.1).
class ICipher {
 public:
  virtual ~ICipher() = default;
  GSTACK_RT virtual void crypt(uint32_t count, uint8_t bearer, uint8_t dir,
                               std::span<uint8_t> data) const noexcept = 0;
};

class Nea0 final : public ICipher {
 public:
  GSTACK_RT void crypt(uint32_t count, uint8_t bearer, uint8_t dir,
                       std::span<uint8_t> data) const noexcept override;
};

// SNOW 3G. The S-box look-ups depend on the key: not constant-time against code that shares the
// L1 cache.
class Nea1 final : public ICipher {
 public:
  explicit Nea1(const Key128& key) noexcept;
  Nea1(const Key128& key, const detail::Snow3gKernels& kernels) noexcept;
  GSTACK_RT void crypt(uint32_t count, uint8_t bearer, uint8_t dir,
                       std::span<uint8_t> data) const noexcept override;

 private:
  Key128 key_;
  const detail::Snow3gKernels* kernels_;
};

// AES-128 in counter mode.
class Nea2 final : public ICipher {
 public:
  explicit Nea2(const Key128& key) noexcept;
  Nea2(const Key128& key, const detail::AesKernels& kernels) noexcept;
  GSTACK_RT void crypt(uint32_t count, uint8_t bearer, uint8_t dir,
                       std::span<uint8_t> data) const noexcept override;

 private:
  SecretBytes<176> round_keys_;
  const detail::AesKernels* kernels_;
};

// Concrete types for the packet path: one std::visit per batch, no virtual call per packet
// (ran-protocols.md 10.4).
using AnyCipher = std::variant<Nea0, Nea1, Nea2>;
AnyCipher make_cipher(CipherAlgorithm algorithm, const Key128& key) noexcept;

}  // namespace gstack::crypto
