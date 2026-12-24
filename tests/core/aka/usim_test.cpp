#include "tests/core/aka/usim.h"

#include <gtest/gtest.h>

#include "tests/core/security/support.h"

// The reference of the other tests against the test data of 3GPP.
namespace gstack::core::test {
namespace {

TEST(UsimModel, MilenageTestData) {
  const std::vector<Vector> all = vectors("milenage");
  ASSERT_EQ(all.size(), 26U);  // TS 35.207 V17.0.0: 6 sets, TS 35.208 V17.0.0: 20 sets
  for (const Vector& v : all) {
    SCOPED_TRACE(v.source);
    const Milenage::Output out = Milenage{v["k"], v["opc"]}(v["rand"], v["sqn"], v["amf"]);
    EXPECT_EQ(out.mac_a, v["f1"]);
    EXPECT_EQ(out.mac_s, v["f1s"]);
    EXPECT_EQ(out.res, v["f2"]);
    EXPECT_EQ(out.ck, v["f3"]);
    EXPECT_EQ(out.ik, v["f4"]);
    EXPECT_EQ(out.ak, v["f5"]);
    EXPECT_EQ(out.ak_star, v["f5s"]);
  }
}

}  // namespace
}  // namespace gstack::core::test
