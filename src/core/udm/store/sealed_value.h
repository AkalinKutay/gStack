#pragma once

#include <span>
#include <string_view>

#include "core/types.h"

namespace gstack::core::store {

// The key columns of schema.sql: nonce || AES-256-GCM ciphertext || tag (core-network.md 5).
inline constexpr size_t kNonceSize = 12;
inline constexpr size_t kTagSize = 16;

// The associated data ties a value to its place: copied to another row or column it does not open.
Bytes column_aad(std::string_view column, const Supi& supi);  // column: "subscriber.k", ...
Bytes home_key_aad(uint8_t key_id, uint8_t scheme);

class ValueCipher {
 public:
  explicit ValueCipher(const Key256& key) : key_(key) {}

  Bytes seal(BytesView plain, BytesView aad) const;  // random nonce
  // permission_denied: sealed with another key or for another place, or changed
  Result<SecretBuffer<32>> open(BytesView sealed, BytesView aad) const;

 private:
  Key256 key_;
};

// For seal() and the test vectors only: one nonce for two values breaks AES-GCM.
Bytes seal_with_nonce(const Key256& key, std::span<const uint8_t, kNonceSize> nonce,
                      BytesView plain, BytesView aad);

}  // namespace gstack::core::store
