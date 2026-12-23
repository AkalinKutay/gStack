#include "core/security/key_hierarchy.h"

#include <openssl/evp.h>

#include "common/crypto/kdf/kdf.h"

namespace gstack::core {

namespace {

// Clauses are those of TS 33.501 V17.16.0 Annex A.

BytesView octets(std::string_view text) {
  return {reinterpret_cast<const uint8_t*>(text.data()), text.size()};
}

Key256 concatenate(std::span<const uint8_t, 16> a, std::span<const uint8_t, 16> b) {
  Key256 both;
  std::copy(a.begin(), a.end(), both.data());
  std::copy(b.begin(), b.end(), both.data() + a.size());
  return both;
}

// A.8, table A.8-1: the type distinguisher
constexpr uint8_t kNasEncryption = 0x01;
constexpr uint8_t kNasIntegrity = 0x02;

Key128 algorithm_key(const Key256& kamf, uint8_t type, uint8_t algorithm) {
  return crypto::low_128(
      crypto::kdf(kamf.bytes(), 0x69, {std::array{type}, std::array{algorithm}}));
}

}  // namespace

// A.2
Key256 derive_kausf(const Key128& ck, const Key128& ik, std::string_view snn,
                    std::span<const uint8_t, 6> sqn_xor_ak) {
  return crypto::kdf(concatenate(ck.bytes(), ik.bytes()).bytes(), 0x6A, {octets(snn), sqn_xor_ak});
}

// A.4
Key128 derive_res_star(const Key128& ck, const Key128& ik, std::string_view snn, const Rand& rand,
                       BytesView res) {
  return crypto::low_128(
      crypto::kdf(concatenate(ck.bytes(), ik.bytes()).bytes(), 0x6B, {octets(snn), rand.v, res}));
}

// A.5: a plain hash, not the KDF
Key128 derive_hres_star(const Rand& rand, const Key128& res_star) {
  const Key256 message = concatenate(rand.v, res_star.bytes());
  Key256 digest;
  GSTACK_ASSERT(EVP_Digest(message.data(), Key256::size(), digest.data(), nullptr, EVP_sha256(),
                           nullptr) == 1);
  return crypto::low_128(digest);
}

// A.6
Key256 derive_kseaf(const Key256& kausf, std::string_view snn) {
  return crypto::kdf(kausf.bytes(), 0x6C, {octets(snn)});
}

// A.7
Key256 derive_kamf(const Key256& kseaf, const Supi& supi, uint16_t abba) {
  const std::array<uint8_t, 2> abba_octets = {static_cast<uint8_t>(abba >> 8),
                                              static_cast<uint8_t>(abba)};
  return crypto::kdf(kseaf.bytes(), 0x6D, {octets(supi.imsi), abba_octets});
}

namespace security {

Key128 derive_nas_ciphering_key(const Key256& kamf, CipherAlg algorithm) {
  return algorithm_key(kamf, kNasEncryption, static_cast<uint8_t>(algorithm));
}

Key128 derive_nas_integrity_key(const Key256& kamf, IntegrityAlg algorithm) {
  return algorithm_key(kamf, kNasIntegrity, static_cast<uint8_t>(algorithm));
}

// A.9
Key256 derive_kgnb(const Key256& kamf, uint32_t ul_nas_count) {
  constexpr uint8_t k3gppAccess = 0x01;
  const std::array<uint8_t, 4> count = {
      static_cast<uint8_t>(ul_nas_count >> 24), static_cast<uint8_t>(ul_nas_count >> 16),
      static_cast<uint8_t>(ul_nas_count >> 8), static_cast<uint8_t>(ul_nas_count)};
  return crypto::kdf(kamf.bytes(), 0x6E, {count, std::array{k3gppAccess}});
}

}  // namespace security

}  // namespace gstack::core
