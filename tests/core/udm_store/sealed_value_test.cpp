#include "core/udm/store/sealed_value.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <set>
#include <span>
#include <string>
#include <string_view>

#include "tests/core/udm_store/support.h"

namespace gstack::core::store {
namespace {

using testing::hex;
using testing::unhex;

struct Vector {
  const char* key;
  const char* nonce;
  const char* plain;
  const char* aad;
  const char* cipher;
  const char* tag;
};

Key256 to_key(std::string_view digits) {
  const Bytes octets = unhex(digits);
  return Key256(std::span<const uint8_t, 32>(octets));
}

Bytes seal(const Vector& v) {
  const Bytes nonce = unhex(v.nonce);
  return seal_with_nonce(to_key(v.key), std::span<const uint8_t, kNonceSize>(nonce), unhex(v.plain),
                         unhex(v.aad));
}

// NIST CAVP gcmEncryptExtIV256.rsp (CAVS 14.0), Taglen = 128, IVlen = 96:
// PTlen = 0, AADlen = 0, Count 0; PTlen = 128, AADlen = 128, Count 0 to 3; AADlen = 160, Count 0
// to 3.
constexpr Vector kCavp[] = {
    {"b52c505a37d78eda5dd34f20c22540ea1b58963cf8e5bf8ffa85f9f2492505b4", "516c33929df5a3284ff463d7",
     "", "", "", "bdc1ac884d332457a1d2664f168c76f0"},
    {"92e11dcdaa866f5ce790fd24501f92509aacf4cb8b1339d50c9c1240935dd08b", "ac93a1a6145299bde902f21a",
     "2d71bcfa914e4ac045b2aa60955fad24", "1e0889016f67601c8ebea4943bc23ad6",
     "8995ae2e6df3dbf96fac7b7137bae67f", "eca5aa77d51d4a0a14d9c51e1da474ab"},
    {"7da3bccaffb3464178ca7c722379836db50ce0bfb47640b9572163865332e486", "c04fd2e701c3dc62b68738b3",
     "fd671cab1ee21f0df6bb610bf94f0e69", "fec0311013202e4ffdc4204926ae0ddf",
     "6be61b17b7f7d494a7cdf270562f37ba", "5e702a38323fe1160b780d17adad3e96"},
    {"a359b9584beec189527f8842dda6b6d4c6a5db2f889635715fa3bcd7967c0a71", "8616c4cde11b34a944caba32",
     "33a46b7539d64c6e1bdb91ba221e3007", "e1796fca20cb3d3ab0ade69b2a18891e",
     "b0d316e95f3f3390ba10d0274965c62b", "aeaedcf8a012cc32ef25a62790e9334c"},
    {"8c83238e7b3b58278200b54940d779d0a0750673aab0bf2f5808dd15dc1a8c49", "70f8f4ebe408f61a35077956",
     "6e57f8572dd5b2247410f0d4c7424186", "e1cbf83924f1b8d1014b97db56c25a15",
     "4a11acb9611251df01f79f16f8201ffb", "9732be4ad0569586753d90fabb06f62c"},
    {"83688deb4af8007f9b713b47cfa6c73e35ea7a3aa4ecdb414dded03bf7a0fd3a", "0b459724904e010a46901cf3",
     "33d893a2114ce06fc15d55e454cf90c3", "794a14ccd178c8ebfd1379dc704c5e208f9d8424",
     "cc66bee423e3fcd4c0865715e9586696", "0fb291bd3dba94a1dfd8b286cfb97ac5"},
    {"013f549af9ecc2ee0259d5fc2311059cb6f10f6cd6ced3b543babe7438a88251", "e45e759a3bfe4b652dc66d5b",
     "79490d4d233ba594ece1142e310a9857", "b5fe530a5bafce7ae79b3c15471fa68334ab378e",
     "619443034e4437b893a45a4c89fad851", "6da8a991b690ff6a442087a356f8e9e3"},
    {"4b2815c531d2fceab303ec8bca739a97abca9373b7d415ad9d6c6fa9782518cc", "47d647a72b3b5fe19f5d80f7",
     "d3f6a645779e07517bd0688872e0a49b", "20fd79bd0ee538f42b7264a5d098af9a30959bf5",
     "00be3b295899c455110a0ae833140c4d", "d054e3997c0085e87055b79829ec3629"},
    {"2503b909a569f618f7eb186e4c4b81dbfe974c553e2a16a29aea6846293e1a51", "e4fa3dc131a910c75f61a38b",
     "188d542f8a815695c48c3a882158958c", "f80edf9b51f8fd66f57ce9af5967ec028245eb6e",
     "4d39b5494ca12b770099a8eb0c178aca", "adda54ad0c7f848c1c72758406b49355"},
};

TEST(SealedValue, NistCavpVectors) {
  for (const Vector& v : kCavp) {
    SCOPED_TRACE(v.key);
    const Bytes sealed = seal(v);
    EXPECT_EQ(hex(sealed), std::string(v.nonce) + v.cipher + v.tag);
    const auto opened = ValueCipher(to_key(v.key)).open(sealed, unhex(v.aad));
    ASSERT_TRUE(opened);
    EXPECT_EQ(hex(opened.value().bytes()), v.plain);
  }
}

// NIST, "AES-GCM" example values (csrc.nist.gov, AES_GCM.pdf), GCM-AES256 example 5
TEST(SealedValue, NistExample) {
  const Vector v{"feffe9928665731c6d6a8f9467308308feffe9928665731c6d6a8f9467308308",
                 "cafebabefacedbaddecaf888",
                 "d9313225f88406e5a55909c5aff5269a86a7a9531534f7da2e4c303d8a318a72"
                 "1c3c0c95956809532fcf0e2449a6b525b16aedf5aa0de657ba637b39",
                 "3ad77bb40d7a3660a89ecaf32466ef97f5d3d585",
                 "522dc1f099567d07f47f37a32a84427d643a8cdcbfe5c0c97598a2bd2555d1aa"
                 "8cb08e48590dbb3da7b08b1056828838c5f61e6393ba7a0abcc9f662",
                 "e097195f4532da895fb917a5a55c6aa0"};
  EXPECT_EQ(hex(seal(v)), std::string(v.nonce) + v.cipher + v.tag);
}

// The octets of the table in core-network.md 5.
TEST(SealedValue, AssociatedData) {
  EXPECT_EQ(hex(column_aad("subscriber.k", Supi{"001010000000001"})),
            "737562736372696265722e6b"
            "00"
            "303031303130303030303030303031");
  EXPECT_EQ(hex(home_key_aad(0xFE, 2)),
            "686f6d655f6b65792e70726976"
            "00"
            "fe02");
}

class Sealed : public ::testing::Test {
 protected:
  const ValueCipher cipher_{to_key(kCavp[1].key)};
  const Bytes plain_ = unhex("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f");
  const Bytes aad_ = unhex("0a0b0c");
  const Bytes sealed_ = cipher_.seal(plain_, aad_);

  void refused(const Bytes& sealed, const Bytes& aad) {
    const auto opened = cipher_.open(sealed, aad);
    ASSERT_FALSE(opened);
    EXPECT_EQ(opened.error().code, Errc::permission_denied);
  }
};

TEST_F(Sealed, OpensOnlyUnchanged) {
  ASSERT_EQ(sealed_.size(), 12U + 32U + 16U);
  ASSERT_TRUE(cipher_.open(sealed_, aad_));
  for (size_t i = 0; i < sealed_.size(); ++i) {
    SCOPED_TRACE(i);
    Bytes changed = sealed_;
    changed[i] ^= 1;
    refused(changed, aad_);
  }
  for (size_t size = 0; size < sealed_.size(); ++size) {
    SCOPED_TRACE(size);
    refused(Bytes(sealed_.begin(), sealed_.begin() + static_cast<std::ptrdiff_t>(size)), aad_);
  }
  Bytes longer = sealed_;
  longer.push_back(0);
  refused(longer, aad_);
}

TEST_F(Sealed, OpensOnlyInItsPlace) {
  refused(sealed_, unhex("0a0b0d"));
  refused(sealed_, unhex("0a0b"));
  refused(sealed_, {});
  const ValueCipher other(to_key(kCavp[2].key));
  EXPECT_FALSE(other.open(sealed_, aad_));
}

TEST_F(Sealed, EveryNonceIsNew) {
  std::set<std::string> nonces;
  constexpr size_t kValues = 10'000;
  for (size_t i = 0; i < kValues; ++i) {
    nonces.insert(hex(BytesView(cipher_.seal(plain_, aad_)).first(kNonceSize)));
  }
  EXPECT_EQ(nonces.size(), kValues);
}

}  // namespace
}  // namespace gstack::core::store
