#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>

#include <algorithm>
#include <memory>

#include "tests/core/amf_gmm/support.h"

// 128-NIA2 and 128-NEA2 with the keys of TS 33.501 V17.16.0 A.8, from OpenSSL only.
namespace gstack::core::amf::test {
namespace {

// S = FC || algorithm type || 0x0001 || algorithm identity || 0x0001; the low 128 bits count.
std::array<uint8_t, 16> nas_key(const Key256& kamf, uint8_t type, uint8_t algorithm) {
  const std::array<uint8_t, 7> s{0x69, type, 0x00, 0x01, algorithm, 0x00, 0x01};
  std::array<uint8_t, 32> out{};
  unsigned size = 0;
  GSTACK_ASSERT(HMAC(EVP_sha256(), kamf.data(), 32, s.data(), s.size(), out.data(), &size) !=
                nullptr);
  std::array<uint8_t, 16> key{};
  std::copy(out.begin() + 16, out.end(), key.begin());
  return key;
}

// COUNT || BEARER || DIRECTION || 26 zero bits, TS 33.401 B.1.3 and B.2.3; NAS connection 1
std::array<uint8_t, 16> first_block(uint32_t count, bool downlink) {
  std::array<uint8_t, 16> block{};
  for (size_t i = 0; i < 4; ++i) {
    block[i] = static_cast<uint8_t>(count >> (24 - 8 * i));
  }
  block[4] = static_cast<uint8_t>(1U << 3 | (downlink ? 1U : 0U) << 2);
  return block;
}

}  // namespace

Bytes NasEnd::crypt(uint32_t count, bool downlink, BytesView data) const {
  GSTACK_ASSERT(ciphering_ == CipherAlg::nea2);
  const std::array<uint8_t, 16> key = nas_key(kamf_, 0x01, 2);
  const std::array<uint8_t, 16> iv = first_block(count, downlink);
  const std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)> context(
      EVP_CIPHER_CTX_new(), &EVP_CIPHER_CTX_free);
  Bytes out(data.size());
  int size = 0;
  GSTACK_ASSERT(
      EVP_EncryptInit_ex(context.get(), EVP_aes_128_ctr(), nullptr, key.data(), iv.data()) == 1);
  GSTACK_ASSERT(EVP_EncryptUpdate(context.get(), out.data(), &size, data.data(),
                                  static_cast<int>(data.size())) == 1);
  return out;
}

std::array<uint8_t, 4> NasEnd::mac(uint32_t count, bool downlink, BytesView covered) const {
  GSTACK_ASSERT(integrity_ == IntegrityAlg::nia2);
  const std::array<uint8_t, 16> key = nas_key(kamf_, 0x02, 2);
  const std::array<uint8_t, 16> block = first_block(count, downlink);
  Bytes message(block.begin(), block.begin() + 8);
  message.insert(message.end(), covered.begin(), covered.end());
  std::array<char, 12> cipher{"AES-128-CBC"};
  const std::array<OSSL_PARAM, 2> parameters{
      OSSL_PARAM_construct_utf8_string(OSSL_MAC_PARAM_CIPHER, cipher.data(), 0),
      OSSL_PARAM_construct_end()};
  std::array<uint8_t, 16> tag{};
  size_t size = 0;
  GSTACK_ASSERT(EVP_Q_mac(nullptr, "CMAC", nullptr, nullptr, parameters.data(), key.data(),
                          key.size(), message.data(), message.size(), tag.data(), tag.size(),
                          &size) != nullptr);
  return {tag[0], tag[1], tag[2], tag[3]};
}

}  // namespace gstack::core::amf::test
