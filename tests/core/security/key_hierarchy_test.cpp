#include "core/security/key_hierarchy.h"

#include <gtest/gtest.h>

#include "tests/core/security/reference.h"

// TS 33.501 has no numbers for the key tree. Each input string S is written down here from
// TS 33.501 V17.16.0 Annex A and TS 33.220 V17.4.0 B.2.0 (FC || P0 || L0 || P1 || L1 ...); OpenSSL
// computes the HMAC over it. CK, IK, AK and RES are those of TS 35.208 4.3.1.

namespace gstack::core {
namespace {

using test::fixed;
using test::from_hex;
using test::hmac_sha256;
using test::last;
using test::operator+;
using test::to_bytes;

class KeyHierarchy : public testing::Test {
 protected:
  const std::string snn_ = "5G:mnc093.mcc208.3gppnetwork.org";
  // The same in ASCII, with its length 0x0020 behind it
  const Bytes snn_parameter_ =
      from_hex("35473a6d6e633039332e6d63633230382e336770706e6574776f726b2e6f72670020");

  const Bytes rand_ = from_hex("23553cbe9637a89d218ae64dae47bf35");
  const Bytes sqn_xor_ak_ = from_hex("55f328b43577");  // ff9bb4d0b607 xor aa689c648370
  const Bytes ck_ = from_hex("b40ba9a3c58b2a05bbf0d987b21bf8cb");
  const Bytes ik_ = from_hex("f769bcd751044604127672711c6d3441");
  const Bytes res_ = from_hex("a54211d5e3ba50bf");

  const Bytes kausf_ =
      hmac_sha256(ck_ + ik_, from_hex("6a") + snn_parameter_ + sqn_xor_ak_ + from_hex("0006"));
  const Bytes res_star_ =
      last(hmac_sha256(ck_ + ik_, from_hex("6b") + snn_parameter_ + rand_ + from_hex("0010") +
                                      res_ + from_hex("0008")),
           16);
  const Bytes kseaf_ = hmac_sha256(kausf_, from_hex("6c") + snn_parameter_);
  // IMSI in ASCII, length 15; ABBA 0x0000, length 2
  const Supi supi_{"208930000000003"};
  const Bytes kamf_ = hmac_sha256(kseaf_, from_hex("6d323038393330303030303030303033000f00000002"));
};

TEST_F(KeyHierarchy, ServingNetworkNameInAscii) {
  const Bytes ascii(snn_parameter_.begin(), snn_parameter_.end() - 2);
  EXPECT_EQ(std::string(ascii.begin(), ascii.end()), snn_);
  EXPECT_EQ(ascii.size(), 0x20U);
}

TEST_F(KeyHierarchy, Kausf) {
  EXPECT_EQ(to_bytes(derive_kausf(fixed<Key128>(ck_), fixed<Key128>(ik_), snn_,
                                  std::span<const uint8_t, 6>(sqn_xor_ak_))
                         .bytes()),
            kausf_);
}

TEST_F(KeyHierarchy, ResStar) {
  EXPECT_EQ(to_bytes(derive_res_star(fixed<Key128>(ck_), fixed<Key128>(ik_), snn_,
                                     fixed<Rand>(rand_), res_)
                         .bytes()),
            res_star_);
  // L2 follows the length of RES: TUAK has 4 and 16 octets, too.
  const Bytes long_res(16, 0x5A);
  EXPECT_EQ(to_bytes(derive_res_star(fixed<Key128>(ck_), fixed<Key128>(ik_), snn_,
                                     fixed<Rand>(rand_), long_res)
                         .bytes()),
            last(hmac_sha256(ck_ + ik_, from_hex("6b") + snn_parameter_ + rand_ + from_hex("0010") +
                                            long_res + from_hex("0010")),
                 16));
}

TEST_F(KeyHierarchy, HresStar) {
  EXPECT_EQ(to_bytes(derive_hres_star(fixed<Rand>(rand_), fixed<Key128>(res_star_)).bytes()),
            last(test::sha256(rand_ + res_star_), 16));
}

TEST_F(KeyHierarchy, Kseaf) {
  EXPECT_EQ(to_bytes(derive_kseaf(fixed<Key256>(kausf_), snn_).bytes()), kseaf_);
}

TEST_F(KeyHierarchy, Kamf) {
  EXPECT_EQ(to_bytes(derive_kamf(fixed<Key256>(kseaf_), supi_, 0x0000).bytes()), kamf_);
  EXPECT_EQ(to_bytes(derive_kamf(fixed<Key256>(kseaf_), supi_, 0x1234).bytes()),
            hmac_sha256(kseaf_, from_hex("6d323038393330303030303030303033000f12340002")));
}

TEST_F(KeyHierarchy, NasKeys) {
  const Key256 kamf = fixed<Key256>(kamf_);
  // Type distinguisher 1 for ciphering, 2 for integrity (table A.8-1), then the algorithm identity
  EXPECT_EQ(to_bytes(security::derive_nas_ciphering_key(kamf, CipherAlg::nea1).bytes()),
            last(hmac_sha256(kamf_, from_hex("69010001010001")), 16));
  EXPECT_EQ(to_bytes(security::derive_nas_ciphering_key(kamf, CipherAlg::nea2).bytes()),
            last(hmac_sha256(kamf_, from_hex("69010001020001")), 16));
  EXPECT_EQ(to_bytes(security::derive_nas_integrity_key(kamf, IntegrityAlg::nia1).bytes()),
            last(hmac_sha256(kamf_, from_hex("69020001010001")), 16));
  EXPECT_EQ(to_bytes(security::derive_nas_integrity_key(kamf, IntegrityAlg::nia2).bytes()),
            last(hmac_sha256(kamf_, from_hex("69020001020001")), 16));
}

TEST_F(KeyHierarchy, Kgnb) {
  // UL NAS COUNT as 32 bits, then 3GPP access (table A.9-1)
  EXPECT_EQ(to_bytes(security::derive_kgnb(fixed<Key256>(kamf_), 0x00010203).bytes()),
            hmac_sha256(kamf_, from_hex("6e000102030004010001")));
}

}  // namespace
}  // namespace gstack::core
