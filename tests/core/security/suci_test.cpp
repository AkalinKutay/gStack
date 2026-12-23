#include <gtest/gtest.h>

#include "core/security/ecies.h"
#include "tests/core/security/reference.h"

namespace gstack::core {
namespace {

using security::ecies_decrypt;
using security::EciesProfile;
using test::fixed;
using test::from_hex;
using test::last;
using test::operator+;
using test::Vector;

constexpr uint8_t kKeyId = 27;

HomeNetworkKey home_key(const Vector& v) {
  return {kKeyId, v["scheme"].at(0), fixed<Key256>(v["private_key"])};
}

// IMSI 274012 001002086 of TS 33.501 C.4
Suci suci(const Vector& v, const Bytes& output) {
  return {{"274", "012"}, "0", v["scheme"].at(0), kKeyId, output};
}

Bytes scheme_output(const Vector& v) { return v["public_key"] + v["ciphertext"] + v["mac"]; }

// C.4.3.1 and C.4.4.1: the test data with an IMSI
std::vector<Vector> imsi_vectors() {
  std::vector<Vector> found;
  for (const Vector& v : test::vectors("ecies")) {
    if (v.has("icb")) {
      found.push_back(v);
    }
  }
  EXPECT_EQ(found.size(), 2U);
  return found;
}

// Another plaintext under the ephemeral key of the test data: its shared secret, and so EK, ICB and
// MK, stay the same.
Bytes conceal(const Vector& v, const Bytes& plaintext) {
  const Bytes ciphertext = test::aes128_ctr(v["enc_key"], v["icb"], plaintext);
  const Bytes mac = test::hmac_sha256(v["mac_key"], ciphertext);
  return v["public_key"] + ciphertext + Bytes(mac.begin(), mac.begin() + 8);
}

// TS 33.501 V17.16.0 C.4.3 and C.4.4; C.4.3.2 and C.4.4.2 are user names of 17 octets.
TEST(Ecies, TestData) {
  const std::vector<Vector> all = test::vectors("ecies");
  ASSERT_EQ(all.size(), 4U);
  for (const Vector& v : all) {
    const auto profile = static_cast<EciesProfile>(v["scheme"].at(0));
    const Result<Bytes> plaintext =
        ecies_decrypt(profile, fixed<Key256>(v["private_key"]), scheme_output(v));
    ASSERT_TRUE(plaintext) << v;
    EXPECT_EQ(plaintext.value(), v["plaintext"]) << v;
  }
}

TEST(Ecies, LongCiphertexts) {
  for (const Vector& v : imsi_vectors()) {
    Bytes plaintext(1000);
    for (size_t i = 0; i < plaintext.size(); ++i) {
      plaintext[i] = static_cast<uint8_t>(i * 7);
    }
    const Result<Bytes> opened =
        ecies_decrypt(static_cast<EciesProfile>(v["scheme"].at(0)), fixed<Key256>(v["private_key"]),
                      conceal(v, plaintext));
    ASSERT_TRUE(opened);
    EXPECT_EQ(opened.value(), plaintext);
  }
}

TEST(Suci, NullSchemeTestData) {
  // C.4.2.1
  const Suci null{{"274", "012"}, "0", 0, 0, from_hex("00012080f6")};
  EXPECT_EQ(deconceal(null, {}).value().imsi, "274012001002086");
}

TEST(Suci, ProfileTestData) {
  for (const Vector& v : imsi_vectors()) {
    HomeNetworkKey other_id = home_key(v);
    other_id.key_id = kKeyId + 1;
    other_id.private_key = {};
    const Result<Supi> supi =
        deconceal(suci(v, scheme_output(v)), std::array{other_id, home_key(v)});
    ASSERT_TRUE(supi) << v;
    EXPECT_EQ(supi.value().imsi, "274012001002086") << v;
  }
}

TEST(Suci, KeyMustHaveTheIdAndTheSchemeOfTheSuci) {
  for (const Vector& v : imsi_vectors()) {
    const Suci good = suci(v, scheme_output(v));
    EXPECT_EQ(deconceal(good, {}).error().code, Errc::not_found);
    HomeNetworkKey key = home_key(v);
    key.key_id = 1;
    EXPECT_EQ(deconceal(good, std::array{key}).error().code, Errc::not_found);
    key = home_key(v);
    key.scheme = static_cast<uint8_t>(3 - key.scheme);
    EXPECT_EQ(deconceal(good, std::array{key}).error().code, Errc::not_found);
    // Schemes of the operator (12 to 15) and reserved ones, TS 33.501 C.1
    for (const uint8_t scheme : {uint8_t{3}, uint8_t{12}, uint8_t{15}}) {
      Suci other = good;
      other.scheme = scheme;
      key = home_key(v);
      key.scheme = scheme;
      EXPECT_EQ(deconceal(other, std::array{key}).error().code, Errc::not_found);
    }
  }
}

TEST(Suci, EveryChangedOctetIsNoticed) {
  for (const Vector& v : imsi_vectors()) {
    const Bytes good = scheme_output(v);
    const size_t key_size = v["public_key"].size();
    for (size_t i = 0; i < good.size(); ++i) {
      Bytes changed = good;
      changed[i] ^= 0x01;
      const Result<Supi> supi = deconceal(suci(v, changed), std::array{home_key(v)});
      ASSERT_FALSE(supi) << v << " octet " << i;
      // A changed x of profile B is a point of the curve or not.
      const bool no_point = i < key_size && supi.error().code == Errc::parse_error;
      EXPECT_TRUE(no_point || supi.error().code == Errc::permission_denied) << v << " octet " << i;
    }
    HomeNetworkKey other_key = home_key(v);
    other_key.private_key.data()[16] ^= 0x01;
    EXPECT_EQ(deconceal(suci(v, good), std::array{other_key}).error().code,
              Errc::permission_denied);
  }
}

TEST(Suci, EveryLengthIsHandled) {
  for (const Vector& v : imsi_vectors()) {
    const Bytes good = scheme_output(v);
    const size_t shortest = v["public_key"].size() + 8;
    for (size_t size = 0; size < good.size(); ++size) {
      const Bytes cut(good.begin(), good.begin() + static_cast<std::ptrdiff_t>(size));
      EXPECT_EQ(deconceal(suci(v, cut), std::array{home_key(v)}).error().code,
                size < shortest ? Errc::parse_error : Errc::permission_denied)
          << v << " size " << size;
    }
  }
}

TEST(Suci, UnusablePublicKeysAreMalformed) {
  const std::vector<Vector> all = imsi_vectors();
  const Bytes rest(13, 0);
  const auto code = [&](const Vector& v, const Bytes& public_key) {
    return deconceal(suci(v, public_key + rest), std::array{home_key(v)}).error().code;
  };
  // Points of small order: the shared secret would be 0 (RFC 7748 6.1).
  const Vector& a = all.at(0);
  EXPECT_EQ(code(a, Bytes(32, 0)), Errc::parse_error);
  Bytes one(32, 0);
  one[0] = 1;
  EXPECT_EQ(code(a, one), Errc::parse_error);

  const Vector& b = all.at(1);
  const Bytes x = last(b["public_key"], 32);
  for (const char* prefix : {"00", "01", "04", "05", "06", "07", "ff"}) {
    EXPECT_EQ(code(b, from_hex(prefix) + x), Errc::parse_error) << prefix;
  }
  // x = p, which is 0 modulo p, and x = 2^256 - 1. SEC 2 2.4.2: p of secp256r1
  EXPECT_EQ(code(b, from_hex("02ffffffff00000001000000000000000000000000ffffffffffffffffffffffff")),
            Errc::parse_error);
  EXPECT_EQ(code(b, Bytes{0x02} + Bytes(32, 0xFF)), Errc::parse_error);
}

TEST(Suci, UnusablePrivateKeyIsAnInternalError) {
  const Vector b = imsi_vectors().at(1);
  HomeNetworkKey key = home_key(b);
  key.private_key = {};
  EXPECT_EQ(deconceal(suci(b, scheme_output(b)), std::array{key}).error().code, Errc::internal);
  // SEC 2 2.4.2: the order n of the group; private keys are 1 to n - 1.
  key.private_key =
      fixed<Key256>(from_hex("ffffffff00000000ffffffffffffffffbce6faada7179e84f3b9cac2fc632551"));
  EXPECT_EQ(deconceal(suci(b, scheme_output(b)), std::array{key}).error().code, Errc::internal);
}

TEST(Suci, MsinCoding) {
  struct Case {
    const char* output;
    const char* imsi;  // null: malformed
  };
  constexpr std::array kCases = {
      Case{"21436587f9", "274012123456789"},  // 9 digits: 0xF behind the last one
      Case{"21436587", "27401212345678"},
      Case{"f1", "2740121"},
      Case{"2143658709", nullptr},  // 10 digits: an IMSI of 16
      Case{"", nullptr},
      Case{"ff", nullptr},    // no digit
      Case{"f121", nullptr},  // filler before the last octet
      Case{"2f", nullptr},
      Case{"2143658a", nullptr},
      Case{"214365a7", nullptr},
      Case{"214365870921436587", nullptr},
  };
  for (const Vector& v : imsi_vectors()) {
    for (const Case& c : kCases) {
      const Bytes plaintext = from_hex(c.output);
      const Suci null{{"274", "012"}, "0", 0, 0, plaintext};
      for (const Suci& s : {null, suci(v, conceal(v, plaintext))}) {
        const Result<Supi> supi = deconceal(s, std::array{home_key(v)});
        ASSERT_EQ(static_cast<bool>(supi), c.imsi != nullptr) << c.output;
        if (supi) {
          EXPECT_EQ(supi.value().imsi, c.imsi);
        } else {
          EXPECT_EQ(supi.error().code, Errc::parse_error) << c.output;
        }
      }
    }
  }
}

TEST(Suci, HomeNetworkIsPartOfTheImsi) {
  const Bytes msin = from_hex("2143658709");
  // MNC of 2 digits: 10 digits of MSIN
  EXPECT_EQ(deconceal({{"001", "01"}, "0", 0, 0, msin}, {}).value().imsi, "001011234567890");
  for (const PlmnId& home : {PlmnId{"01", "01"}, PlmnId{"0011", "01"}, PlmnId{"00a", "01"},
                             PlmnId{"001", "1"}, PlmnId{"001", "0101"}, PlmnId{"001", "0f"}}) {
    EXPECT_EQ(deconceal({home, "0", 0, 0, from_hex("21")}, {}).error().code, Errc::parse_error)
        << home.mcc << ' ' << home.mnc;
  }
}

}  // namespace
}  // namespace gstack::core
