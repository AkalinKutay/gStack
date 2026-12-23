#include "tests/ims/fake_diameter/milenage.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <string>
#include <string_view>

namespace gstack::fake_diameter {
namespace {

// TS 35.208 V17.0.0 4.3
struct TestSet {
  std::string_view k, rand, sqn, amf, op, opc, f1, f1s, f2, f5, f3, f4, f5s;
};

constexpr std::array kSets{
    TestSet{"465b5ce8b199b49faa5f0a2ee238a6bc", "23553cbe9637a89d218ae64dae47bf35", "ff9bb4d0b607",
            "b9b9", "cdc202d5123e20f62b6d676ac72cb318", "cd63cb71954a9f4e48a5994e37a02baf",
            "4a9ffac354dfafb3", "01cfaf9ec4e871e9", "a54211d5e3ba50bf", "aa689c648370",
            "b40ba9a3c58b2a05bbf0d987b21bf8cb", "f769bcd751044604127672711c6d3441", "451e8beca43b"},
    TestSet{"fec86ba6eb707ed08905757b1bb44b8f", "9f7c8d021accf4db213ccff0c7f71a6a", "9d0277595ffc",
            "725c", "dbc59adcb6f9a0ef735477b7fadf8374", "1006020f0a478bf6b699f15c062e42b3",
            "9cabc3e99baf7281", "95814ba2b3044324", "8011c48c0c214ed2", "33484dc2136b",
            "5dbdbb2954e8f3cde665b046179a5098", "59a92d3b476a0443487055cf88b2307b", "deacdd848cc6"},
    TestSet{"9e5944aea94b81165c82fbf9f32db751", "ce83dbc54ac0274a157c17f80d017bd6", "0b604a81eca8",
            "9e09", "223014c5806694c007ca1eeef57f004f", "a64a507ae1a2a98bb88eb4210135dc87",
            "74a58220cba84c49", "ac2cc74a96871837", "f365cd683cd92e96", "f0b9c08ad02e",
            "e203edb3971574f5a94b0d61b816345d", "0c4524adeac041c4dd830d20854fc46b", "6085a86c6f63"},
    TestSet{"4ab1deb05ca6ceb051fc98e77d026a84", "74b0cd6031a1c8339b2b6ce2b8c4a186", "e880a1b580b6",
            "9f07", "2d16c5cd1fdf6b22383584e3bef2a8d8", "dcf07cbd51855290b92a07a9891e523e",
            "49e785dd12626ef2", "9e85790336bb3fa2", "5860fc1bce351e7e", "31e11a609118",
            "7657766b373d1c2138f307e3de9242f9", "1c42e960d89b8fa99f2744e0708ccb53", "fe2555e54aa9"},
    TestSet{"a0e2971b6822e8d354a18cc235624ecb", "08eff828b13fdb562722c65c7f30a9b2", "db5c066481e0",
            "716b", "323792faca21fb4d5d6f13c145a9d2c1", "82a26f22bba9e9488f949a10d98e9cc4",
            "9485fe24621cb9f6", "bce325ce03e2e9b9", "4bc2212d8624910a", "a2f858aa9e5d",
            "08cef6d004ec61471a3c3cda048137fa", "ed0318ca5deb9206272f6e8fa64ba411", "74e76fbbec38"},
};

template <size_t N>
std::array<uint8_t, N> octets(std::string_view hex) {
  std::array<uint8_t, N> out{};
  const Bytes bytes = from_hex(hex).value();
  EXPECT_EQ(bytes.size(), N);
  std::copy_n(bytes.begin(), N, out.begin());
  return out;
}

uint64_t number(std::string_view hex) { return std::stoull(std::string(hex), nullptr, 16); }

TEST(Milenage, ReproducesTheSpecificationTestSets) {
  for (const TestSet& set : kSets) {
    const AkaKeys keys{octets<16>(set.k), octets<16>(set.opc)};
    EXPECT_EQ(derive_opc(keys.k, octets<16>(set.op)), keys.opc);
    const MilenageOutput out =
        milenage(keys, octets<16>(set.rand), octets<6>(set.sqn), octets<2>(set.amf));
    EXPECT_EQ(to_hex(out.mac_a), set.f1);
    EXPECT_EQ(to_hex(out.mac_s), set.f1s);
    EXPECT_EQ(to_hex(out.res), set.f2);
    EXPECT_EQ(to_hex(out.ck), set.f3);
    EXPECT_EQ(to_hex(out.ik), set.f4);
    EXPECT_EQ(to_hex(out.ak), set.f5);
    EXPECT_EQ(to_hex(out.ak_s), set.f5s);
  }
}

TEST(Milenage, PutsSqnAmfAndMacIntoAutn) {
  const TestSet& set = kSets[0];
  const AkaVector vector = make_vector({octets<16>(set.k), octets<16>(set.opc)},
                                       octets<16>(set.rand), number(set.sqn), octets<2>(set.amf));
  // ff9bb4d0b607 xor aa689c648370
  EXPECT_EQ(to_hex(vector.autn),
            "55f328b43577"
            "b9b9"
            "4a9ffac354dfafb3");
  EXPECT_EQ(to_hex(vector.rand), set.rand);
  EXPECT_EQ(to_hex(vector.xres), set.f2);
  EXPECT_EQ(to_hex(vector.ck), set.f3);
  EXPECT_EQ(to_hex(vector.ik), set.f4);
}

// SQN_MS ff9bb4d0b607 with the keys and RAND of set 1. SQN_MS xor f5* is a xor of two values of
// the set; MAC-S for the all-zero AMF was computed with another AES implementation (Python
// cryptography), whose f1 and f1* match the set.
constexpr std::string_view kAuts =
    "ba853f3c123c"
    "cf44e93596e355c6";

TEST(Milenage, ReadsTheSqnOfTheUeFromAuts) {
  const TestSet& set = kSets[0];
  const AkaKeys keys{octets<16>(set.k), octets<16>(set.opc)};
  EXPECT_EQ(sqn_from_auts(keys, octets<16>(set.rand), *from_hex(kAuts)), number(set.sqn));
}

TEST(Milenage, RejectsAForgedAuts) {
  const TestSet& set = kSets[0];
  const AkaKeys keys{octets<16>(set.k), octets<16>(set.opc)};
  Bytes auts = *from_hex(kAuts);
  for (size_t i = 0; i < auts.size(); ++i) {
    Bytes forged = auts;
    forged[i] ^= 1U;
    EXPECT_EQ(sqn_from_auts(keys, octets<16>(set.rand), forged), std::nullopt) << i;
  }
  auts.pop_back();
  EXPECT_EQ(sqn_from_auts(keys, octets<16>(set.rand), auts), std::nullopt);
}

}  // namespace
}  // namespace gstack::fake_diameter
