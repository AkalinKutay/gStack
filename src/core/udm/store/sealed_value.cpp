#include "core/udm/store/sealed_value.h"

#include <openssl/evp.h>
#include <openssl/rand.h>

#include <algorithm>
#include <array>
#include <memory>
#include <span>
#include <string_view>

namespace gstack::core::store {
namespace {

struct FreeContext {
  void operator()(EVP_CIPHER_CTX* context) const noexcept { EVP_CIPHER_CTX_free(context); }
};
using Context = std::unique_ptr<EVP_CIPHER_CTX, FreeContext>;

Error refused() {
  return {Errc::permission_denied,
          "an encrypted value does not belong to its place in the database or to the key file"};
}

// column || 0x00 || place
Bytes make_aad(std::string_view column, BytesView place) {
  Bytes aad(column.size() + 1 + place.size());
  std::copy(column.begin(), column.end(), aad.begin());
  std::copy(place.begin(), place.end(), aad.end() - static_cast<std::ptrdiff_t>(place.size()));
  return aad;
}

}  // namespace

Bytes column_aad(std::string_view column, const Supi& supi) {
  return make_aad(column, Bytes(supi.imsi.begin(), supi.imsi.end()));
}

Bytes home_key_aad(uint8_t key_id, uint8_t scheme) {
  return make_aad("home_key.priv", std::array{key_id, scheme});
}

// OpenSSL fails here only without memory or entropy. That is fatal: a caller must never store a
// value that was not encrypted.
Bytes seal_with_nonce(const Key256& key, std::span<const uint8_t, kNonceSize> nonce,
                      BytesView plain, BytesView aad) {
  Bytes sealed(kNonceSize + plain.size() + kTagSize);
  std::copy(nonce.begin(), nonce.end(), sealed.begin());
  uint8_t* const text = sealed.data() + kNonceSize;
  const Context context(EVP_CIPHER_CTX_new());
  int size = 0;
  GSTACK_ASSERT(context != nullptr);
  GSTACK_ASSERT(
      EVP_EncryptInit_ex(context.get(), EVP_aes_256_gcm(), nullptr, key.data(), nonce.data()) == 1);
  GSTACK_ASSERT(aad.empty() || EVP_EncryptUpdate(context.get(), nullptr, &size, aad.data(),
                                                 static_cast<int>(aad.size())) == 1);
  GSTACK_ASSERT(plain.empty() || EVP_EncryptUpdate(context.get(), text, &size, plain.data(),
                                                   static_cast<int>(plain.size())) == 1);
  GSTACK_ASSERT(EVP_EncryptFinal_ex(context.get(), text + plain.size(), &size) == 1);
  GSTACK_ASSERT(
      EVP_CIPHER_CTX_ctrl(context.get(), EVP_CTRL_GCM_GET_TAG, kTagSize, text + plain.size()) == 1);
  return sealed;
}

Bytes ValueCipher::seal(BytesView plain, BytesView aad) const {
  std::array<uint8_t, kNonceSize> nonce{};
  GSTACK_ASSERT(RAND_bytes(nonce.data(), static_cast<int>(nonce.size())) == 1);
  return seal_with_nonce(key_, nonce, plain, aad);
}

Result<SecretBuffer<32>> ValueCipher::open(BytesView sealed, BytesView aad) const {
  if (sealed.size() < kNonceSize + kTagSize || sealed.size() > kNonceSize + 32 + kTagSize) {
    return refused();
  }
  const size_t text_size = sealed.size() - kNonceSize - kTagSize;
  SecretBuffer<32> plain;
  plain.resize(text_size);
  const BytesView text = sealed.subspan(kNonceSize, text_size);
  std::array<uint8_t, kTagSize> tag{};
  std::copy_n(sealed.end() - kTagSize, kTagSize, tag.begin());

  const Context context(EVP_CIPHER_CTX_new());
  int size = 0;
  GSTACK_ASSERT(context != nullptr);
  GSTACK_ASSERT(EVP_DecryptInit_ex(context.get(), EVP_aes_256_gcm(), nullptr, key_.data(),
                                   sealed.data()) == 1);
  GSTACK_ASSERT(aad.empty() || EVP_DecryptUpdate(context.get(), nullptr, &size, aad.data(),
                                                 static_cast<int>(aad.size())) == 1);
  GSTACK_ASSERT(text.empty() || EVP_DecryptUpdate(context.get(), plain.bytes().data(), &size,
                                                  text.data(), static_cast<int>(text.size())) == 1);
  GSTACK_ASSERT(EVP_CIPHER_CTX_ctrl(context.get(), EVP_CTRL_GCM_SET_TAG, kTagSize, tag.data()) ==
                1);
  std::array<uint8_t, 16> rest{};
  if (EVP_DecryptFinal_ex(context.get(), rest.data(), &size) != 1) {
    return refused();
  }
  return plain;
}

}  // namespace gstack::core::store
