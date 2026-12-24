#include "core/udm/store/home_key.h"

#include <gtest/gtest.h>

#include <array>
#include <span>
#include <string>
#include <string_view>

#include "tests/core/udm_store/support.h"

namespace gstack::core::store {
namespace {

using testing::hex;
using testing::unhex;

Key256 to_key(std::string_view digits) {
  const Bytes octets = unhex(digits);
  return Key256(std::span<const uint8_t, 32>(octets));
}

// TS 33.501 V17.16.0 C.4.3.1 and C.4.4.1: the key pairs of the home network
TEST(HomeKey, PublicKeysOfTheStandard) {
  const Result<Bytes> a = home_public_key(
      1, to_key("c53c22208b61860b06c62e5406a7b330c2b577aa5558981510d128247d38bd1d"));
  ASSERT_TRUE(a);
  EXPECT_EQ(hex(a.value()), "5a8d38864820197c3394b92613b20b91633cbd897119273bf8e4a6f4eec0a650");
  const Result<Bytes> b = home_public_key(
      2, to_key("F1AB1074477EBCC7F554EA1C5FC368B1616730155E0041AC447D6301975FECDA"));
  ASSERT_TRUE(b);
  EXPECT_EQ(hex(b.value()), "0272da71976234ce833a6907425867b82e074d44ef907dfb4b3e21c1c2256ebcd1");
}

// The order n of secp256r1 (FIPS 186-4 D.1.2.3) limits its private keys to 1 to n - 1.
TEST(HomeKey, RangeOfProfileB) {
  constexpr const char* kZero = "0000000000000000000000000000000000000000000000000000000000000000";
  constexpr const char* kOne = "0000000000000000000000000000000000000000000000000000000000000001";
  constexpr const char* kLast = "ffffffff00000000ffffffffffffffffbce6faada7179e84f3b9cac2fc632550";
  constexpr const char* kOrder = "ffffffff00000000ffffffffffffffffbce6faada7179e84f3b9cac2fc632551";
  for (const char* wrong : {kZero, kOrder}) {
    const Result<Bytes> key = home_public_key(2, to_key(wrong));
    ASSERT_FALSE(key) << wrong;
    EXPECT_EQ(key.error().code, Errc::invalid_argument);
  }
  // 1 G and (n - 1) G = -G have the x coordinate of G, and different signs.
  constexpr const char* kGx = "6b17d1f2e12c4247f8bce6e563a440f277037d812deb33a0f4a13945d898c296";
  EXPECT_EQ(hex(home_public_key(2, to_key(kOne)).value()), std::string("03") + kGx);
  EXPECT_EQ(hex(home_public_key(2, to_key(kLast)).value()), std::string("02") + kGx);
}

TEST(HomeKey, GeneratesDifferentKeys) {
  for (const uint8_t scheme : std::array<uint8_t, 2>{1, 2}) {
    const Result<Key256> first = generate_home_key(scheme);
    const Result<Key256> second = generate_home_key(scheme);
    ASSERT_TRUE(first && second);
    EXPECT_FALSE(first.value() == second.value());
    EXPECT_EQ(home_public_key(scheme, first.value()).value().size(), scheme == 1 ? 32U : 33U);
  }
}

TEST(HomeKey, KnowsTwoProfiles) {
  for (const uint8_t scheme : std::array<uint8_t, 3>{0, 3, 15}) {
    EXPECT_FALSE(generate_home_key(scheme));
    EXPECT_FALSE(home_public_key(scheme, Key256()));
  }
}

}  // namespace
}  // namespace gstack::core::store
