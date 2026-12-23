#include "core/security/aes128.h"

namespace gstack::core::security {

Aes128::Aes128(const Key128& key) : context_(EVP_CIPHER_CTX_new()) {
  GSTACK_ASSERT(context_ != nullptr);
  GSTACK_ASSERT(
      EVP_EncryptInit_ex(context_.get(), EVP_aes_128_ecb(), nullptr, key.data(), nullptr) == 1);
  GSTACK_ASSERT(EVP_CIPHER_CTX_set_padding(context_.get(), 0) == 1);
}

Block Aes128::encrypt(const Block& block) {
  Block out;
  int size = 0;
  GSTACK_ASSERT(EVP_EncryptUpdate(context_.get(), out.data(), &size, block.data(),
                                  static_cast<int>(Block::size())) == 1);
  GSTACK_ASSERT(size == static_cast<int>(Block::size()));
  return out;
}

}  // namespace gstack::core::security
