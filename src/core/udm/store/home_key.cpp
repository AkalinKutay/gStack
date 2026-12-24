#include "core/udm/store/home_key.h"

#include <openssl/bn.h>
#include <openssl/ec.h>
#include <openssl/evp.h>
#include <openssl/obj_mac.h>
#include <openssl/rand.h>

#include <memory>

namespace gstack::core::store {
namespace {

constexpr uint8_t kProfileA = 1;
constexpr uint8_t kProfileB = 2;

template <auto Free>
struct Deleter {
  template <class T>
  void operator()(T* object) const noexcept {
    Free(object);
  }
};
using Pkey = std::unique_ptr<EVP_PKEY, Deleter<EVP_PKEY_free>>;
using Group = std::unique_ptr<EC_GROUP, Deleter<EC_GROUP_free>>;
using Point = std::unique_ptr<EC_POINT, Deleter<EC_POINT_free>>;
using Number = std::unique_ptr<BIGNUM, Deleter<BN_clear_free>>;

Error unknown_scheme() { return {Errc::invalid_argument, "the profile must be A or B"}; }

Bytes x25519_public(const Key256& private_key) {
  const Pkey key(
      EVP_PKEY_new_raw_private_key(EVP_PKEY_X25519, nullptr, private_key.data(), Key256::size()));
  GSTACK_ASSERT(key != nullptr);
  Bytes octets(32);
  size_t size = octets.size();
  GSTACK_ASSERT(EVP_PKEY_get_raw_public_key(key.get(), octets.data(), &size) == 1);
  GSTACK_ASSERT(size == octets.size());
  return octets;
}

Result<Bytes> p256_public(const Key256& private_key) {
  const Group group(EC_GROUP_new_by_curve_name(NID_X9_62_prime256v1));
  const Number number(BN_secure_new());
  GSTACK_ASSERT(group != nullptr && number != nullptr);
  GSTACK_ASSERT(BN_bin2bn(private_key.data(), Key256::size(), number.get()) != nullptr);
  BN_set_flags(number.get(), BN_FLG_CONSTTIME);
  if (BN_is_zero(number.get()) || BN_cmp(number.get(), EC_GROUP_get0_order(group.get())) >= 0) {
    return Error{Errc::invalid_argument, "not a private key of secp256r1"};
  }
  const Point point(EC_POINT_new(group.get()));
  GSTACK_ASSERT(point != nullptr);
  GSTACK_ASSERT(EC_POINT_mul(group.get(), point.get(), number.get(), nullptr, nullptr, nullptr) ==
                1);
  Bytes octets(33);
  GSTACK_ASSERT(EC_POINT_point2oct(group.get(), point.get(), POINT_CONVERSION_COMPRESSED,
                                   octets.data(), octets.size(), nullptr) == octets.size());
  return octets;
}

}  // namespace

Result<Bytes> home_public_key(uint8_t scheme, const Key256& private_key) {
  switch (scheme) {
    case kProfileA:
      return x25519_public(private_key);
    case kProfileB:
      return p256_public(private_key);
    default:
      return unknown_scheme();
  }
}

Result<Key256> generate_home_key(uint8_t scheme) {
  if (scheme != kProfileA && scheme != kProfileB) {
    return unknown_scheme();
  }
  Key256 key;
  // Every 32 octets are a key of X25519, and all but one in 2^32 of secp256r1.
  do {
    GSTACK_ASSERT(RAND_priv_bytes(key.data(), static_cast<int>(Key256::size())) == 1);
  } while (!home_public_key(scheme, key));
  return key;
}

}  // namespace gstack::core::store
