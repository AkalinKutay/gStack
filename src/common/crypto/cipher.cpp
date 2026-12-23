#include "common/crypto/cipher.h"

#include "common/crypto/kernels.h"
#include "common/crypto/modes.h"
#include "common/types.h"

namespace gstack::crypto {

// TS 33.501 V17.16.0 D.1: a keystream of zeros.
void Nea0::crypt(uint32_t /*count*/, uint8_t /*bearer*/, uint8_t /*dir*/,
                 std::span<uint8_t> /*data*/) const noexcept {}

Nea1::Nea1(const Key128& key) noexcept : Nea1(key, detail::snow3g_kernels()) {}

Nea1::Nea1(const Key128& key, const detail::Snow3gKernels& kernels) noexcept
    : key_(key), kernels_(&kernels) {}

// TS 33.501 D.2.1.2: 128-EEA1 of TS 33.401 B.1.2, which is UEA2.
void Nea1::crypt(uint32_t count, uint8_t bearer, uint8_t dir,
                 std::span<uint8_t> data) const noexcept {
  detail::uea2_xor(*kernels_, key_, count, bearer, dir, data.data(), data.size());
}

Nea2::Nea2(const Key128& key) noexcept : Nea2(key, detail::aes_kernels()) {}

Nea2::Nea2(const Key128& key, const detail::AesKernels& kernels) noexcept : kernels_(&kernels) {
  static_assert(decltype(round_keys_)::size() == detail::kAesRoundKeysSize);
  kernels.expand_key(key.data(), round_keys_.data());
}

// TS 33.501 D.2.1.3: 128-EEA2 of TS 33.401 V17.7.0 B.1.3.
void Nea2::crypt(uint32_t count, uint8_t bearer, uint8_t dir,
                 std::span<uint8_t> data) const noexcept {
  kernels_->ctr_xor(round_keys_.data(), detail::pack_count(count, bearer, dir), data.data(),
                    data.size());
}

AnyCipher make_cipher(CipherAlgorithm algorithm, const Key128& key) noexcept {
  switch (algorithm) {
    case CipherAlgorithm::kNea0:
      return Nea0{};
    case CipherAlgorithm::kNea1:
      return Nea1{key};
    case CipherAlgorithm::kNea2:
      return Nea2{key};
  }
  fatal(__FILE__, __LINE__, "unknown ciphering algorithm");
}

}  // namespace gstack::crypto
