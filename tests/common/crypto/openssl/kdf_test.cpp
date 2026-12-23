#include "common/crypto/kdf/kdf.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <initializer_list>
#include <string_view>
#include <vector>

#include "tests/common/crypto/packet_stream.h"

namespace gstack::crypto {
namespace {

using test::from_hex;

std::span<const uint8_t> octets(std::string_view text) {
  return {reinterpret_cast<const uint8_t*>(text.data()), text.size()};
}

std::vector<uint8_t> to_vector(const Key256& key) {
  return {key.bytes().begin(), key.bytes().end()};
}

std::vector<uint8_t> concat(std::initializer_list<std::vector<uint8_t>> parts) {
  size_t size = 0;
  for (const auto& part : parts) {
    size += part.size();
  }
  std::vector<uint8_t> all(size);
  auto out = all.begin();
  for (const auto& part : parts) {
    out = std::copy(part.begin(), part.end(), out);
  }
  return all;
}

// RFC 4231, 4.2-4.5, 4.7 and 4.8. Case 5 (4.6) only covers truncated output.
TEST(HmacSha256, Rfc4231) {
  EXPECT_EQ(to_vector(hmac_sha256(std::vector<uint8_t>(20, 0x0b), octets("Hi There"))),
            from_hex("b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7"));
  EXPECT_EQ(to_vector(hmac_sha256(octets("Jefe"), octets("what do ya want for nothing?"))),
            from_hex("5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843"));
  EXPECT_EQ(to_vector(hmac_sha256(std::vector<uint8_t>(20, 0xaa), std::vector<uint8_t>(50, 0xdd))),
            from_hex("773ea91e36800e46854db8ebd09181a72959098b3ef8c122d9635514ced565fe"));
  EXPECT_EQ(to_vector(hmac_sha256(from_hex("0102030405060708090a0b0c0d0e0f10111213141516171819"),
                                  std::vector<uint8_t>(50, 0xcd))),
            from_hex("82558a389a443c0ea4cc819899f2083a85f0faa3e578f8077a2e3ff46729665b"));
  const std::vector<uint8_t> long_key(131, 0xaa);
  EXPECT_EQ(to_vector(hmac_sha256(
                long_key, octets("Test Using Larger Than Block-Size Key - Hash Key First"))),
            from_hex("60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54"));
  EXPECT_EQ(
      to_vector(hmac_sha256(
          long_key, octets("This is a test using a larger than block-size key and a larger than "
                           "block-size data. The key needs to be hashed before being used by the "
                           "HMAC algorithm."))),
      from_hex("9b09ffa71b942fcb27635fbcd5b0e944bfdc63644f0713938a7f51535c3a35e2"));
}

TEST(HmacSha256, EmptyKeyAndMessage) {
  // python3 -c "import hmac; print(hmac.new(b'', b'', 'sha256').hexdigest())"
  EXPECT_EQ(to_vector(hmac_sha256({}, {})),
            from_hex("b613679a0814d9ec772f95d778c35fc5ff1697c493715653c6c712144292c5ad"));
}

// S = FC || P0 || L0 || P1 || L1 written out by hand from TS 33.220 V17.4.0 B.2.0, with the inputs
// of K_AUSF (TS 33.501 V17.16.0 A.2). Expected values: Python hmac over the same octets.
TEST(Kdf, EncodesParameters) {
  std::vector<uint8_t> key(32);
  for (size_t i = 0; i < key.size(); ++i) {
    key[i] = static_cast<uint8_t>(i);
  }
  const std::string_view network = "5G:mnc001.mcc001.3gppnetwork.org";
  const std::vector<uint8_t> sqn = from_hex("010203040506");
  const Key256 derived = kdf(key, 0x6a, {octets(network), sqn});

  const std::vector<uint8_t> s =
      concat({{0x6a}, {network.begin(), network.end()}, {0x00, 0x20}, sqn, {0x00, 0x06}});
  EXPECT_EQ(to_vector(derived), to_vector(hmac_sha256(key, s)));
  EXPECT_EQ(to_vector(derived),
            from_hex("7075846cdc6270301cf7203736c74416a03d6d144b90948b7b92dfceabe7da9c"));
}

// Algorithm keys: FC 0x69, type distinguisher, algorithm identity (TS 33.501 A.8); the 128 least
// significant bits are the key.
TEST(Kdf, AlgorithmKey) {
  std::vector<uint8_t> key(32);
  for (size_t i = 0; i < key.size(); ++i) {
    key[i] = static_cast<uint8_t>(i);
  }
  const Key128 algorithm_key = low_128(kdf(key, 0x69, {from_hex("01"), from_hex("02")}));
  EXPECT_TRUE(algorithm_key == test::key_from_hex("ddc7502d98fad8bb623be6b55f253e93"));
}

TEST(Kdf, LongParameterLength) {
  const std::vector<uint8_t> key(32, 1);
  const std::vector<uint8_t> parameter(0x1234, 0x5a);
  const std::vector<uint8_t> s = concat({{0x70}, parameter, {0x12, 0x34}});
  EXPECT_EQ(to_vector(kdf(key, 0x70, {parameter})), to_vector(hmac_sha256(key, s)));
}

}  // namespace
}  // namespace gstack::crypto
