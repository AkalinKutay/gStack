#include "core/security/tuak/tuak.h"

#include <gtest/gtest.h>

#include "tests/core/security/support.h"

namespace gstack::core::security {
namespace {

using test::fixed;
using test::number;
using test::Vector;

// The test data prints the 200 octets of the state in the order of the bits IN[0] to IN[1599].
KeccakState state(const Bytes& octets) {
  EXPECT_EQ(octets.size(), 200U);
  KeccakState lanes{};
  for (size_t i = 0; i < octets.size(); ++i) {
    lanes[i / 8] |= uint64_t{octets[i]} << (8 * (i % 8));
  }
  return lanes;
}

// TS 35.232 clause 5 (also TS 35.233 clause 5) and the intermediate values of clauses 6 and 7,
// where the state for TOPc, f1, f1*, f2 to f5 and f5* is printed.
TEST(Keccak, TestData) {
  const std::vector<Vector> all = test::vectors("keccak");
  ASSERT_EQ(all.size(), 39U);
  for (const Vector& v : all) {
    KeccakState lanes = state(v["in"]);
    keccak_f1600(lanes);
    EXPECT_EQ(lanes, state(v["out"])) << v;
  }
}

// TS 35.232 clauses 6 (f1, f1*) and 7 (f2 to f5*), TS 35.233 clause 6 (all): all lengths of K, MAC,
// RES, CK and IK, one and two iterations.
TEST(Tuak, TestData) {
  const std::vector<Vector> all = test::vectors("tuak");
  ASSERT_EQ(all.size(), 18U);
  size_t outputs = 0;
  for (const Vector& v : all) {
    const Tuak tuak(v["k"], v["topc"], v["iterations"].at(0), fixed<Rand>(v["rand"]));
    if (v.has("f1")) {
      const auto amf = static_cast<AmfField>(number(v["amf"]));
      Bytes mac(v["f1"].size());
      tuak.f1(number(v["sqn"]), amf, mac);
      EXPECT_EQ(mac, v["f1"]) << v;
      tuak.f1_star(number(v["sqn"]), amf, mac);
      EXPECT_EQ(mac, v["f1s"]) << v;
      ++outputs;
    }
    if (v.has("f2")) {
      Bytes res(v["f2"].size());
      Bytes ck(v["f3"].size());
      Bytes ik(v["f4"].size());
      std::array<uint8_t, 6> ak{};
      tuak.f2345(res, ck, ik, ak);
      EXPECT_EQ(res, v["f2"]) << v;
      EXPECT_EQ(ck, v["f3"]) << v;
      EXPECT_EQ(ik, v["f4"]) << v;
      EXPECT_EQ(test::to_bytes(ak), v["f5"]) << v;
      tuak.f5_star(ak);
      EXPECT_EQ(test::to_bytes(ak), v["f5s"]) << v;
      ++outputs;
    }
  }
  EXPECT_EQ(outputs, 24U);
}

}  // namespace
}  // namespace gstack::core::security
