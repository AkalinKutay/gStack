#pragma once

#include <openssl/evp.h>

#include <memory>

#include "core/types.h"

namespace gstack::core::security {

using Block = crypto::SecretBytes<16>;

// Encrypts single blocks with OpenSSL: the kernels in common/crypto are private to NEA and NIA. Out
// of memory is fatal, as in crypto::kdf().
class Aes128 {
 public:
  explicit Aes128(const Key128& key);
  Block encrypt(const Block& block);

 private:
  struct Free {
    void operator()(EVP_CIPHER_CTX* context) const noexcept { EVP_CIPHER_CTX_free(context); }
  };
  std::unique_ptr<EVP_CIPHER_CTX, Free> context_;  // OpenSSL zeroes the round keys in it
};

}  // namespace gstack::core::security
