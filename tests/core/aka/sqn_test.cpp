#include "core/udm/arpf/sqn.h"

#include <gtest/gtest.h>

#include <set>

#include "tests/core/aka/usim.h"

// TS 33.102 V17.0.0 Annex C with the values of C.3.2: IND has 5 bits, Delta is 2^28.
namespace gstack::core::udm {
namespace {

using test::make_sqn;

constexpr Sqn kMaxSeq = 0x7FF'FFFF'FFFF;  // 43 bits

TEST(Sqn, BothPartsAdvance) {
  EXPECT_EQ(next_sqn(0), make_sqn(1, 1));
  EXPECT_EQ(next_sqn(make_sqn(1, 1)), make_sqn(2, 2));
  EXPECT_EQ(next_sqn(make_sqn(7, 30)), make_sqn(8, 31));
  EXPECT_EQ(next_sqn(make_sqn(8, 31)), make_sqn(9, 0));  // no carry into SEQ
}

TEST(Sqn, ThirtyTwoVectorsUseThirtyTwoPlaces) {
  std::set<Sqn> places;
  Sqn sqn = make_sqn(1000, 17);
  for (int i = 0; i < 32; ++i) {
    sqn = next_sqn(sqn).value();
    places.insert(sqn % 32);
  }
  EXPECT_EQ(places.size(), 32U);
  EXPECT_EQ(sqn, make_sqn(1032, 17));
}

TEST(Sqn, EndsWithItsFortyEightBits) {
  EXPECT_EQ(next_sqn(make_sqn(kMaxSeq - 1, 4)), make_sqn(kMaxSeq, 5));
  EXPECT_EQ(next_sqn(make_sqn(kMaxSeq, 0)), std::nullopt);
  EXPECT_EQ(next_sqn(0xFFFF'FFFF'FFFF), std::nullopt);
}

TEST(Sqn, RangeOfTheUsim) {
  constexpr Sqn kDelta = 268'435'456;
  constexpr Sqn kSeqMs = 5000;
  for (const Sqn ind_ms : {Sqn{0}, Sqn{31}}) {
    for (const Sqn ind : {Sqn{0}, Sqn{31}}) {
      const Sqn sqn_ms = make_sqn(kSeqMs, ind_ms);
      EXPECT_FALSE(usim_accepts(make_sqn(0, ind), sqn_ms));
      EXPECT_FALSE(usim_accepts(make_sqn(kSeqMs - 1, ind), sqn_ms));
      EXPECT_FALSE(usim_accepts(make_sqn(kSeqMs, ind), sqn_ms));
      EXPECT_TRUE(usim_accepts(make_sqn(kSeqMs + 1, ind), sqn_ms));
      EXPECT_TRUE(usim_accepts(make_sqn(kSeqMs + kDelta, ind), sqn_ms));
      EXPECT_FALSE(usim_accepts(make_sqn(kSeqMs + kDelta + 1, ind), sqn_ms));
      EXPECT_FALSE(usim_accepts(make_sqn(kMaxSeq, ind), sqn_ms));
    }
  }
}

}  // namespace
}  // namespace gstack::core::udm
