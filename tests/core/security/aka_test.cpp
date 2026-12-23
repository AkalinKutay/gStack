#include <gtest/gtest.h>

#include "core/security/milenage.h"
#include "core/security/tuak/tuak.h"
#include "tests/core/security/support.h"

namespace gstack::core {
namespace {

using security::Aes128;
using security::Block;
using security::Milenage;
using security::Tuak;
using test::fixed;
using test::operator+;
using test::number;
using test::to_bytes;
using test::Vector;

// The Rijndael sets of TS 35.207 clause 3 and TS 35.208 3.3.2, and the inputs and outputs of every
// encryption that TS 35.207 clauses 4 to 6 print.
TEST(Aes128, TestData) {
  const std::vector<Vector> all = test::vectors("aes");
  ASSERT_EQ(all.size(), 62U);
  for (const Vector& v : all) {
    Aes128 aes(fixed<Key128>(v["key"]));
    EXPECT_EQ(to_bytes(aes.encrypt(fixed<Block>(v["in"])).bytes()), v["out"]) << v;
  }
}

// TS 35.207 test sets 1 to 6, TS 35.208 4.3.1 to 4.3.20.
TEST(MilenageFunctions, TestData) {
  const std::vector<Vector> all = test::vectors("milenage");
  ASSERT_EQ(all.size(), 26U);
  for (const Vector& v : all) {
    Milenage milenage(fixed<Key128>(v["k"]), fixed<Key128>(v["opc"]), fixed<Rand>(v["rand"]));
    const Sqn sqn = number(v["sqn"]);
    const auto amf = static_cast<AmfField>(number(v["amf"]));
    std::array<uint8_t, 8> mac{};
    milenage.f1(sqn, amf, mac);
    EXPECT_EQ(to_bytes(mac), v["f1"]) << v;
    milenage.f1_star(sqn, amf, mac);
    EXPECT_EQ(to_bytes(mac), v["f1s"]) << v;
    std::array<uint8_t, 8> res{};
    std::array<uint8_t, 16> ck{};
    std::array<uint8_t, 16> ik{};
    std::array<uint8_t, 6> ak{};
    milenage.f2345(res, ck, ik, ak);
    EXPECT_EQ(to_bytes(res), v["f2"]) << v;
    EXPECT_EQ(to_bytes(ck), v["f3"]) << v;
    EXPECT_EQ(to_bytes(ik), v["f4"]) << v;
    EXPECT_EQ(to_bytes(ak), v["f5"]) << v;
    milenage.f5_star(ak);
    EXPECT_EQ(to_bytes(ak), v["f5s"]) << v;
  }
}

AkaKeys aka_keys(AkaKind kind, const Bytes& k, const Bytes& opc, uint8_t res_len,
                 uint8_t iterations = 1) {
  AkaKeys keys;
  keys.kind = kind;
  EXPECT_TRUE(keys.k.assign(k) && keys.opc.assign(opc));
  keys.res_len = res_len;
  keys.tuak_iterations = iterations;
  return keys;
}

void expect_f2345(const AkaVector& vector, const Vector& v) {
  EXPECT_EQ(to_bytes(vector.res.bytes()), v["f2"]) << v;
  EXPECT_EQ(to_bytes(vector.ck.bytes()), v["f3"]) << v;
  EXPECT_EQ(to_bytes(vector.ik.bytes()), v["f4"]) << v;
  EXPECT_EQ(to_bytes(vector.ak.bytes()), v["f5"]) << v;
}

TEST(AkaAlgorithm, MilenageTestData) {
  const std::vector<Vector> all = test::vectors("milenage");
  ASSERT_EQ(all.size(), 26U);
  for (const Vector& v : all) {
    const auto aka = make_aka(aka_keys(AkaKind::milenage, v["k"], v["opc"], 8));
    ASSERT_TRUE(aka);
    const AkaVector vector = aka.value()->generate(fixed<Rand>(v["rand"]), number(v["sqn"]),
                                                   static_cast<AmfField>(number(v["amf"])));
    EXPECT_EQ(to_bytes(vector.mac_a), v["f1"]) << v;
    expect_f2345(vector, v);
  }
}

// Only the sets with the lengths of 3GPP systems fit through AkaAlgorithm: the lengths go into the
// functions, so the others have other outputs.
TEST(AkaAlgorithm, TuakTestData) {
  size_t macs = 0;
  size_t keys = 0;
  for (const Vector& v : test::vectors("tuak")) {
    if (v.source.starts_with("35.232")) {
      continue;  // the same sets
    }
    const bool f1 = v["f1"].size() == 8;
    const bool f2345 = v["f2"].size() <= 16 && v["f3"].size() == 16 && v["f4"].size() == 16;
    if (!f1 && !f2345) {
      continue;
    }
    const uint8_t res_len = f2345 ? static_cast<uint8_t>(v["f2"].size()) : uint8_t{8};
    const auto aka =
        make_aka(aka_keys(AkaKind::tuak, v["k"], v["topc"], res_len, v["iterations"].at(0)));
    ASSERT_TRUE(aka);
    const AkaVector vector = aka.value()->generate(fixed<Rand>(v["rand"]), number(v["sqn"]),
                                                   static_cast<AmfField>(number(v["amf"])));
    if (f1) {
      EXPECT_EQ(to_bytes(vector.mac_a), v["f1"]) << v;
      ++macs;
    }
    if (f2345) {
      expect_f2345(vector, v);
      ++keys;
    }
  }
  EXPECT_EQ(macs, 2U);  // sets 1 and 5
  EXPECT_EQ(keys, 3U);  // sets 1, 2 and 4: RES of 4, 8 and 16 octets
}

Auts auts(const Bytes& sqn, const Bytes& ak, BytesView mac_s) {
  Bytes octets = sqn;
  for (size_t i = 0; i < octets.size(); ++i) {
    octets[i] = static_cast<uint8_t>(octets[i] ^ ak[i]);
  }
  return fixed<Auts>(octets + to_bytes(mac_s));
}

// AUTS as the USIM computes it, TS 33.102 V17.0.0 6.3.3: SQN_MS xor f5*(RAND) || f1*(SQN_MS || RAND
// || AMF) with AMF = 0. The f5* is that of the test data. The f1* of the test data belongs to
// another AMF, so it must be refused; the right one comes from the functions tested above.
template <class Functions>
void expect_resync(const AkaAlgorithm& aka, Functions functions, const Vector& v) {
  const Rand rand = fixed<Rand>(v["rand"]);
  const Sqn sqn = number(v["sqn"]);
  std::array<uint8_t, 8> mac_s{};
  functions.f1_star(sqn, 0, mac_s);
  const Auts good = auts(v["sqn"], v["f5s"], mac_s);
  const ResyncResult result = aka.resync(rand, good);
  EXPECT_EQ(result.sqn_ms, sqn) << v;
  EXPECT_TRUE(result.mac_s_valid) << v;

  functions.f1_star(sqn, static_cast<AmfField>(number(v["amf"])), mac_s);
  const ResyncResult other_amf = aka.resync(rand, auts(v["sqn"], v["f5s"], mac_s));
  EXPECT_EQ(other_amf.sqn_ms, sqn) << v;
  EXPECT_FALSE(other_amf.mac_s_valid) << v;

  for (size_t i = 0; i < good.v.size(); ++i) {
    Auts changed = good;
    changed.v[i] ^= 0x10;
    EXPECT_FALSE(aka.resync(rand, changed).mac_s_valid) << v << " octet " << i;
  }
  Rand other_rand = rand;
  other_rand.v[0] ^= 1;
  EXPECT_FALSE(aka.resync(other_rand, good).mac_s_valid) << v;
}

TEST(AkaAlgorithm, MilenageResync) {
  for (const Vector& v : test::vectors("milenage")) {
    const auto aka = make_aka(aka_keys(AkaKind::milenage, v["k"], v["opc"], 8));
    ASSERT_TRUE(aka);
    expect_resync(*aka.value(),
                  Milenage(fixed<Key128>(v["k"]), fixed<Key128>(v["opc"]), fixed<Rand>(v["rand"])),
                  v);
  }
}

TEST(AkaAlgorithm, TuakResync) {
  size_t sets = 0;
  for (const Vector& v : test::vectors("tuak")) {
    if (!v.has("f1") || !v.has("f5s")) {
      continue;
    }
    const uint8_t iterations = v["iterations"].at(0);
    const auto aka = make_aka(aka_keys(AkaKind::tuak, v["k"], v["topc"], 8, iterations));
    ASSERT_TRUE(aka);
    expect_resync(*aka.value(), Tuak(v["k"], v["topc"], iterations, fixed<Rand>(v["rand"])), v);
    ++sets;
  }
  EXPECT_EQ(sets, 6U);
}

TEST(AkaAlgorithm, TheWholeSqnRangeIsAccepted) {
  const auto aka = make_aka(aka_keys(AkaKind::milenage, Bytes(16, 1), Bytes(16, 2), 8));
  ASSERT_TRUE(aka);
  const Sqn largest = (Sqn{1} << 48) - 1;
  EXPECT_NE(aka.value()->generate({}, largest, 0x8000).mac_a,
            aka.value()->generate({}, 0, 0x8000).mac_a);
  EXPECT_DEATH((void)aka.value()->generate({}, largest + 1, 0x8000), "48 bits");
}

TEST(AkaAlgorithm, KeyAndResLengths) {
  struct Case {
    AkaKind kind;
    size_t k, opc;
    uint8_t res_len, iterations;
    bool valid;
  };
  constexpr AkaKind kMilenage = AkaKind::milenage;
  constexpr AkaKind kTuak = AkaKind::tuak;
  for (const Case& c : {
           Case{kMilenage, 16, 16, 8, 1, true},
           Case{kMilenage, 32, 16, 8, 1, false},
           Case{kMilenage, 15, 16, 8, 1, false},
           Case{kMilenage, 16, 32, 8, 1, false},
           Case{kMilenage, 16, 0, 8, 1, false},
           Case{kMilenage, 16, 16, 4, 1, false},
           Case{kMilenage, 16, 16, 16, 1, false},
           Case{kTuak, 16, 32, 4, 1, true},
           Case{kTuak, 32, 32, 8, 255, true},
           Case{kTuak, 32, 32, 16, 2, true},
           Case{kTuak, 24, 32, 8, 1, false},
           Case{kTuak, 0, 32, 8, 1, false},
           Case{kTuak, 16, 16, 8, 1, false},
           Case{kTuak, 16, 32, 0, 1, false},
           Case{kTuak, 16, 32, 5, 1, false},
           Case{kTuak, 16, 32, 32, 1, false},
           Case{kTuak, 16, 32, 8, 0, false},
       }) {
    const auto aka =
        make_aka(aka_keys(c.kind, Bytes(c.k, 1), Bytes(c.opc, 2), c.res_len, c.iterations));
    ASSERT_EQ(static_cast<bool>(aka), c.valid) << c.k << ' ' << c.opc << ' ' << +c.res_len;
    if (aka) {
      EXPECT_EQ(aka.value()->generate({}, 1, 0).res.size(), c.res_len);
    } else {
      EXPECT_EQ(aka.error().code, Errc::invalid_argument);
    }
  }
}

}  // namespace
}  // namespace gstack::core
