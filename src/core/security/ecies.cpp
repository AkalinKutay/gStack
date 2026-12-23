#include "core/security/ecies.h"

#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/kdf.h>

#include <bit>
#include <memory>

#include "common/crypto/kdf/kdf.h"
#include "core/security/aes128.h"

namespace gstack::core::security {

namespace {

struct Free {
  void operator()(EVP_PKEY* p) const noexcept { EVP_PKEY_free(p); }
  void operator()(EVP_PKEY_CTX* p) const noexcept { EVP_PKEY_CTX_free(p); }
  void operator()(EVP_KDF* p) const noexcept { EVP_KDF_free(p); }
  void operator()(EVP_KDF_CTX* p) const noexcept { EVP_KDF_CTX_free(p); }
};
template <class T>
using Handle = std::unique_ptr<T, Free>;

constexpr size_t kMacSize = 8;

// SEC 1 compressed point: 0x02 or 0x03 || x
constexpr size_t public_key_size(EciesProfile profile) {
  return profile == EciesProfile::a ? 32 : 33;
}

// OpenSSL calls secp256r1 by its ANSI X9.62 name.
Handle<EVP_PKEY> p256_key(int selection, OSSL_PARAM key) {
  std::array<char, 11> group = {"prime256v1"};
  std::array<OSSL_PARAM, 3> params = {
      OSSL_PARAM_construct_utf8_string(OSSL_PKEY_PARAM_GROUP_NAME, group.data(), 0), key,
      OSSL_PARAM_construct_end()};
  const Handle<EVP_PKEY_CTX> context(EVP_PKEY_CTX_new_from_name(nullptr, "EC", nullptr));
  EVP_PKEY* result = nullptr;
  if (context == nullptr || EVP_PKEY_fromdata_init(context.get()) != 1 ||
      EVP_PKEY_fromdata(context.get(), &result, selection, params.data()) != 1) {
    return nullptr;
  }
  return Handle<EVP_PKEY>(result);
}

// Null: not a private key of the curve.
Handle<EVP_PKEY> load_private_key(EciesProfile profile, const Key256& key) {
  if (profile == EciesProfile::a) {
    return Handle<EVP_PKEY>(
        EVP_PKEY_new_raw_private_key(EVP_PKEY_X25519, nullptr, key.data(), Key256::size()));
  }
  // Integers in an OSSL_PARAM have the byte order of the CPU.
  static_assert(std::endian::native == std::endian::little);
  Key256 scalar;
  std::reverse_copy(key.bytes().begin(), key.bytes().end(), scalar.data());
  Handle<EVP_PKEY> loaded =
      p256_key(EVP_PKEY_KEYPAIR,
               OSSL_PARAM_construct_BN(OSSL_PKEY_PARAM_PRIV_KEY, scalar.data(), Key256::size()));
  if (loaded == nullptr) {
    return nullptr;
  }
  // 0 and values from the group order on
  const Handle<EVP_PKEY_CTX> context(EVP_PKEY_CTX_new(loaded.get(), nullptr));
  if (context == nullptr || EVP_PKEY_private_check(context.get()) != 1) {
    return nullptr;
  }
  return loaded;
}

// Null: not a point of the curve.
Handle<EVP_PKEY> load_public_key(EciesProfile profile, BytesView key) {
  if (profile == EciesProfile::a) {
    return Handle<EVP_PKEY>(
        EVP_PKEY_new_raw_public_key(EVP_PKEY_X25519, nullptr, key.data(), key.size()));
  }
  Bytes point(key.begin(), key.end());  // OSSL_PARAM is not const
  return p256_key(EVP_PKEY_PUBLIC_KEY, OSSL_PARAM_construct_octet_string(
                                           OSSL_PKEY_PARAM_PUB_KEY, point.data(), point.size()));
}

// false: the peer sent a point of small order (RFC 7748 6.1).
bool agree(EVP_PKEY* own, EVP_PKEY* peer, Key256& shared) {
  const Handle<EVP_PKEY_CTX> context(EVP_PKEY_CTX_new(own, nullptr));
  size_t size = Key256::size();
  return context != nullptr && EVP_PKEY_derive_init(context.get()) == 1 &&
         EVP_PKEY_derive_set_peer(context.get(), peer) == 1 &&
         EVP_PKEY_derive(context.get(), shared.data(), &size) == 1 && size == Key256::size();
}

struct KeyingData {
  Key128 encryption_key;
  Block counter;  // ICB
  Key256 mac_key;
};

// ANSI-X9.63-KDF with SHA-256; SharedInfo1 is the ephemeral public key as it was sent.
KeyingData derive_keying_data(Key256& shared, BytesView public_key) {
  Bytes info(public_key.begin(), public_key.end());
  std::array<char, 7> digest = {"SHA256"};
  const std::array<OSSL_PARAM, 4> params = {
      OSSL_PARAM_construct_utf8_string(OSSL_KDF_PARAM_DIGEST, digest.data(), 0),
      OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_KEY, shared.data(), Key256::size()),
      OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_INFO, info.data(), info.size()),
      OSSL_PARAM_construct_end()};
  const Handle<EVP_KDF> kdf(EVP_KDF_fetch(nullptr, "X963KDF", nullptr));
  GSTACK_ASSERT(kdf != nullptr);
  const Handle<EVP_KDF_CTX> context(EVP_KDF_CTX_new(kdf.get()));
  crypto::SecretBytes<64> data;
  GSTACK_ASSERT(context != nullptr &&
                EVP_KDF_derive(context.get(), data.data(), data.size(), params.data()) == 1);
  const std::span<const uint8_t, 64> octets = std::as_const(data).bytes();
  return {Key128(octets.subspan<0, 16>()), Block(octets.subspan<16, 16>()),
          Key256(octets.subspan<32, 32>())};
}

// The last 32 bits of the block are the counter (C.3.4.0).
void increment(Block& counter) {
  for (size_t i = Block::size(); i > Block::size() - 4; --i) {
    if (++counter.data()[i - 1] != 0) {
      return;
    }
  }
}

// AES-128 in counter mode. The CTR mode of OpenSSL counts with all 128 bits.
void apply_keystream(const KeyingData& keys, std::span<uint8_t> data) {
  Aes128 aes(keys.encryption_key);
  Block counter = keys.counter;
  for (; !data.empty(); data = data.subspan(std::min(Block::size(), data.size()))) {
    const Block keystream = aes.encrypt(counter);
    for (size_t i = 0; i < std::min(Block::size(), data.size()); ++i) {
      data[i] = static_cast<uint8_t>(data[i] ^ keystream.data()[i]);
    }
    increment(counter);
  }
}

}  // namespace

Result<Bytes> ecies_decrypt(EciesProfile profile, const Key256& private_key,
                            BytesView scheme_output) {
  const size_t key_size = public_key_size(profile);
  if (scheme_output.size() < key_size + kMacSize) {
    return Error{Errc::parse_error, "the ECIES scheme output is too short"};
  }
  const BytesView public_key = scheme_output.first(key_size);
  const BytesView ciphertext =
      scheme_output.subspan(key_size, scheme_output.size() - key_size - kMacSize);
  const BytesView mac = scheme_output.last(kMacSize);

  const Handle<EVP_PKEY> own = load_private_key(profile, private_key);
  if (own == nullptr) {
    return Error{Errc::internal, "the private key of the home network is not valid"};
  }
  const Handle<EVP_PKEY> peer = load_public_key(profile, public_key);
  Key256 shared;
  if (peer == nullptr || !agree(own.get(), peer.get(), shared)) {
    return Error{Errc::parse_error, "the ephemeral public key is not valid"};
  }
  const KeyingData keys = derive_keying_data(shared, public_key);

  const Key256 expected = crypto::hmac_sha256(keys.mac_key.bytes(), ciphertext);
  if (!crypto::ct_equal(expected.bytes().first<kMacSize>(), mac)) {
    return Error{Errc::permission_denied, "wrong MAC tag in the ECIES scheme output"};
  }
  Bytes plaintext(ciphertext.begin(), ciphertext.end());
  apply_keystream(keys, plaintext);
  return plaintext;
}

}  // namespace gstack::core::security
