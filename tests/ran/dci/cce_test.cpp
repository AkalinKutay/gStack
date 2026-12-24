#include "ran/mac/dci/cce.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

#include "common/rt/guard.h"

namespace gstack::ran {
namespace {

std::vector<int> candidates(uint32_t hash, uint8_t n_cce, uint8_t level, uint8_t n) {
  const CceList list = [&] {
    const rt::RtScope scope;
    return cce_candidates(hash, n_cce, level, n);
  }();
  return {list.begin(), list.end()};
}

using Cces = std::vector<int>;

TEST(UssHash, IsTheRecursionOfTheStandard) {
  // TS 38.213 V17.14.0 10.1: Y(-1) = RNTI, Y(n) = (A Y(n - 1)) mod 65537
  const auto a = [](int coreset) {
    return coreset % 3 == 0 ? 39827 : coreset % 3 == 1 ? 39829 : 39839;
  };
  for (int coreset = 0; coreset < 12; ++coreset) {
    for (const int rnti : {1, 0x4601, 0x7FFF, 0x8000, 0xF000, 0xFFEF, 0xFFFF}) {
      int64_t y = rnti;
      for (int slot = 0; slot < 20; ++slot) {
        y = y * a(coreset) % 65537;
        const uint32_t hash = [&] {
          const rt::RtScope scope;
          return uss_hash(static_cast<Rnti>(rnti), static_cast<uint8_t>(coreset),
                          static_cast<uint8_t>(slot));
        }();
        ASSERT_EQ(hash, y) << coreset << ' ' << rnti << ' ' << slot;
      }
    }
  }
  // By hand: 39829 * 17921 = 713775509 = 65537 * 10891 + 12042; 39829 * 12042 = 479620818
  // = 65537 * 7318 + 21052
  EXPECT_EQ(uss_hash(17921, 1, 0), 12042U);
  EXPECT_EQ(uss_hash(17921, 1, 1), 21052U);
}

TEST(CceCandidates, OfCommonSearchSpaces) {
  // CORESET 0 of 48 RBs and 1 symbol: 8 CCEs
  EXPECT_EQ(candidates(kCssHash, 8, 4, 1), (Cces{0}));
  EXPECT_EQ(candidates(kCssHash, 8, 8, 1), (Cces{0}));
  // Type0, TS 38.213 V17.14.0 Table 10.1-1: 4, 2 and 1 candidates of level 4, 8 and 16
  EXPECT_EQ(candidates(kCssHash, 8, 4, 4), (Cces{0, 0, 4, 4}));
  EXPECT_EQ(candidates(kCssHash, 8, 8, 2), (Cces{0, 0}));
  EXPECT_EQ(candidates(kCssHash, 8, 16, 1), Cces{});
  EXPECT_EQ(candidates(kCssHash, 16, 4, 4), (Cces{0, 4, 8, 12}));
}

TEST(CceCandidates, OfTheUeSpecificSearchSpace) {
  // Search space 2 in CORESET 1: 2, 2 and 1 candidates of level 2, 4 and 8 (ran-protocols.md 2.4).
  // C-RNTI 17921, slot 0: Y = 12042. 20 MHz, 8 CCEs:
  EXPECT_EQ(candidates(12042, 8, 2, 2), (Cces{4, 0}));  // 2 * (12042 mod 4), 2 * (12044 mod 4)
  EXPECT_EQ(candidates(12042, 8, 4, 2), (Cces{0, 4}));  // 4 * (12042 mod 2), 4 * (12043 mod 2)
  EXPECT_EQ(candidates(12042, 8, 8, 1), (Cces{0}));
  // 40 MHz, 17 CCEs: floor(17 / 4) = 4, floor(17 / 8) = 2
  EXPECT_EQ(candidates(12042, 17, 2, 2), (Cces{4, 12}));  // 2 * (12042 mod 8), 2 * (12046 mod 8)
  EXPECT_EQ(candidates(12042, 17, 4, 2), (Cces{8, 0}));   // 4 * (12042 mod 4), 4 * (12044 mod 4)
  EXPECT_EQ(candidates(12042, 17, 8, 1), (Cces{0}));
  // Slot 1: Y = 21052
  EXPECT_EQ(candidates(21052, 17, 2, 2), (Cces{8, 0}));
}

TEST(CceCandidates, FollowTheFormulaAndStayInTheCoreset) {
  for (int n_cce = 1; n_cce <= 135; ++n_cce) {  // 270 RBs, 3 symbols
    for (const int level : {1, 2, 4, 8, 16}) {
      for (const int n : {1, 2, 3, 4, 5, 6, 8}) {
        for (const int hash : {0, 1, 12042, 65535, 65536}) {
          Cces expected;
          for (int m = 0; m < n && level <= n_cce; ++m) {
            expected.push_back(level * ((hash + m * n_cce / (level * n)) % (n_cce / level)));
            ASSERT_LE(expected.back() + level, n_cce);
          }
          ASSERT_EQ(candidates(static_cast<uint32_t>(hash), static_cast<uint8_t>(n_cce),
                               static_cast<uint8_t>(level), static_cast<uint8_t>(n)),
                    expected);
        }
      }
    }
  }
}

TEST(CceCandidates, NoneWithoutALevelOrCandidates) {
  EXPECT_EQ(candidates(12042, 8, 0, 1), Cces{});
  EXPECT_EQ(candidates(12042, 8, 2, 0), Cces{});
  EXPECT_EQ(candidates(12042, 0, 1, 1), Cces{});
}

}  // namespace
}  // namespace gstack::ran
