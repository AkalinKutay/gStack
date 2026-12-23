#include "tests/core/security/reference.h"

#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>

#include <memory>

namespace gstack::core::test {

Bytes hmac_sha256(const Bytes& key, const Bytes& message) {
  Bytes mac(32);
  EXPECT_NE(HMAC(EVP_sha256(), key.data(), static_cast<int>(key.size()), message.data(),
                 message.size(), mac.data(), nullptr),
            nullptr);
  return mac;
}

Bytes sha256(const Bytes& message) {
  Bytes digest(32);
  EXPECT_EQ(
      EVP_Digest(message.data(), message.size(), digest.data(), nullptr, EVP_sha256(), nullptr), 1);
  return digest;
}

Bytes aes128_cmac(const Bytes& key, const Bytes& message) {
  const std::unique_ptr<EVP_MAC, decltype(&EVP_MAC_free)> mac(
      EVP_MAC_fetch(nullptr, "CMAC", nullptr), EVP_MAC_free);
  const std::unique_ptr<EVP_MAC_CTX, decltype(&EVP_MAC_CTX_free)> context(
      EVP_MAC_CTX_new(mac.get()), EVP_MAC_CTX_free);
  std::string cipher = "AES-128-CBC";
  const std::array<OSSL_PARAM, 2> params = {
      OSSL_PARAM_construct_utf8_string(OSSL_MAC_PARAM_CIPHER, cipher.data(), 0),
      OSSL_PARAM_construct_end()};
  Bytes out(16);
  size_t size = 0;
  EXPECT_EQ(EVP_MAC_init(context.get(), key.data(), key.size(), params.data()), 1);
  EXPECT_EQ(EVP_MAC_update(context.get(), message.data(), message.size()), 1);
  EXPECT_EQ(EVP_MAC_final(context.get(), out.data(), &size, out.size()), 1);
  EXPECT_EQ(size, out.size());
  return out;
}

Bytes aes128_ctr(const Bytes& key, const Bytes& counter_block, const Bytes& data) {
  const std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)> context(
      EVP_CIPHER_CTX_new(), EVP_CIPHER_CTX_free);
  EXPECT_EQ(EVP_EncryptInit_ex(context.get(), EVP_aes_128_ctr(), nullptr, key.data(),
                               counter_block.data()),
            1);
  Bytes out(data.size());
  int size = 0;
  EXPECT_EQ(EVP_EncryptUpdate(context.get(), out.data(), &size, data.data(),
                              static_cast<int>(data.size())),
            1);
  EXPECT_EQ(static_cast<size_t>(size), out.size());
  return out;
}

}  // namespace gstack::core::test
