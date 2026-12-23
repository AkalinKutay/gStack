#include "common/crypto/kdf/kdf.h"

#include <openssl/evp.h>
#include <openssl/hmac.h>

#include <limits>
#include <vector>

#include "common/types.h"

namespace gstack::crypto {

Key256 hmac_sha256(std::span<const uint8_t> key, std::span<const uint8_t> message) noexcept {
  GSTACK_ASSERT(key.size() <= static_cast<size_t>(std::numeric_limits<int>::max()));
  // HMAC() takes a null key as "keep the previous key".
  static constexpr uint8_t kNoKey = 0;
  const uint8_t* const key_data = key.empty() ? &kNoKey : key.data();
  Key256 digest;
  unsigned size = 0;
  GSTACK_ASSERT(HMAC(EVP_sha256(), key_data, static_cast<int>(key.size()), message.data(),
                     message.size(), digest.data(), &size) != nullptr);
  GSTACK_ASSERT(size == Key256::size());
  return digest;
}

Key256 kdf(std::span<const uint8_t> key, uint8_t fc,
           std::initializer_list<std::span<const uint8_t>> parameters) noexcept {
  size_t size = 1;
  for (const auto& p : parameters) {
    GSTACK_ASSERT(p.size() <= 0xffff);
    size += p.size() + 2;
  }
  std::vector<uint8_t> s;
  s.reserve(size);
  s.push_back(fc);
  for (const auto& p : parameters) {
    s.insert(s.end(), p.begin(), p.end());
    s.push_back(static_cast<uint8_t>(p.size() >> 8));
    s.push_back(static_cast<uint8_t>(p.size() & 0xff));
  }
  Key256 derived = hmac_sha256(key, s);
  secure_zero(s.data(), s.size());  // parameters can be keys: K_gNB or NH in A.10
  return derived;
}

Key128 low_128(const Key256& derived) noexcept { return Key128(derived.bytes().last<16>()); }

}  // namespace gstack::crypto
