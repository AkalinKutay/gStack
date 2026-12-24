#include "phy/sequences/sync.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <span>

#include "tests/vectors/io/vector_file.h"

namespace gstack::phy {
namespace {

using vectors::VectorFile;

static_assert(pss(0)[0] == 1 && sss(0)[0] == 1);  // usable for constant tables

TEST(Sync, EveryCell) {
  const VectorFile file = VectorFile::open("sequences/sync.vec");
  const std::span<const int8_t> all_pss = file["all"]["pss"].array<int8_t>();
  const std::span<const int8_t> all_sss = file["all"]["sss"].array<int8_t>();
  ASSERT_EQ(all_pss.size(), 3 * kSyncLength);
  ASSERT_EQ(all_sss.size(), 1008 * kSyncLength);
  for (uint32_t n_id = 0; n_id < 1008; ++n_id) {
    EXPECT_TRUE(std::ranges::equal(pss(n_id), all_pss.subspan(n_id % 3 * kSyncLength, kSyncLength)))
        << n_id;
    EXPECT_TRUE(std::ranges::equal(sss(n_id), all_sss.subspan(n_id * kSyncLength, kSyncLength)))
        << n_id;
  }
}

}  // namespace
}  // namespace gstack::phy
