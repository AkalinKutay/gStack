#include "core/smf/ip_pool/ipv4_pool.h"

#include <gtest/gtest.h>

#include <vector>

namespace gstack::core::smf {
namespace {

constexpr uint32_t kNet = 0x0A2D0000;  // 10.45.0.0

// 10.45.0.0/29: 1 to 6 are hosts, 1 is the TUN device.
class SmallPool : public testing::Test {
 protected:
  std::optional<uint32_t> next() {
    const std::optional<Ipv4> address = pool_.allocate();
    return address ? std::optional(address->addr - kNet) : std::nullopt;
  }
  Ipv4Pool pool_{{{kNet}, 29}, {kNet + 1}};
};

TEST_F(SmallPool, LeavesOutNetworkBroadcastAndGateway) {
  std::vector<uint32_t> given;
  while (const auto address = next()) {
    given.push_back(*address);
  }
  EXPECT_EQ(given, (std::vector<uint32_t>{2, 3, 4, 5, 6}));
  EXPECT_EQ(pool_.in_use(), 5U);
}

TEST_F(SmallPool, AReleasedAddressIsTheLastToComeBack) {
  EXPECT_EQ(next(), 2U);
  EXPECT_EQ(next(), 3U);
  pool_.release({kNet + 3});
  pool_.release({kNet + 2});
  for (const uint32_t expected : {4U, 5U, 6U, 3U, 2U}) {
    EXPECT_EQ(next(), expected);
  }
  EXPECT_FALSE(next());
  pool_.release({kNet + 5});
  EXPECT_EQ(next(), 5U);
  EXPECT_FALSE(next());
}

TEST_F(SmallPool, AStaticAddressBelongsToItsSubscriber) {
  EXPECT_TRUE(pool_.allocate_static({kNet + 3}));
  EXPECT_EQ(next(), 2U);
  EXPECT_EQ(next(), 4U);
  pool_.release({kNet + 3});
  EXPECT_EQ(next(), 5U);
  EXPECT_EQ(next(), 6U);
  EXPECT_FALSE(next());
  EXPECT_TRUE(pool_.allocate_static({kNet + 3}));
}

TEST(Ipv4Pool, StaticAddressesAreKnownFromTheStart) {
  // core-network.md 6.5: also before their subscribers have asked for a session
  const std::vector<Ipv4> addresses{{kNet + 2}, {kNet + 5}};
  Ipv4Pool pool({{kNet}, 29}, {kNet + 1}, addresses);
  EXPECT_EQ(pool.allocate(), Ipv4{kNet + 3});
  EXPECT_EQ(pool.allocate(), Ipv4{kNet + 4});
  EXPECT_EQ(pool.allocate(), Ipv4{kNet + 6});
  EXPECT_FALSE(pool.allocate());
  EXPECT_TRUE(pool.allocate_static({kNet + 5}));
  pool.release({kNet + 5});
  EXPECT_FALSE(pool.allocate());
  EXPECT_TRUE(pool.allocate_static({kNet + 5}));
}

TEST_F(SmallPool, AStaticAddressInUseIsKeptForItsSubscriber) {
  EXPECT_EQ(next(), 2U);
  EXPECT_EQ(next(), 3U);
  pool_.release({kNet + 3});  // waits in the queue
  const Result<void> refused = pool_.allocate_static({kNet + 2});
  ASSERT_FALSE(refused);
  EXPECT_EQ(refused.error().code, Errc::no_resource);
  EXPECT_TRUE(pool_.allocate_static({kNet + 3}));
  pool_.release({kNet + 2});
  for (const uint32_t expected : {4U, 5U, 6U}) {
    EXPECT_EQ(next(), expected);
  }
  EXPECT_FALSE(next());
  EXPECT_TRUE(pool_.allocate_static({kNet + 2}));
}

TEST_F(SmallPool, AStaticAddressMustBeAUsableOne) {
  for (const uint32_t address : {kNet - 1, kNet, kNet + 1, kNet + 7, kNet + 8}) {
    const Result<void> refused = pool_.allocate_static({address});
    ASSERT_FALSE(refused) << address;
    EXPECT_EQ(refused.error().code, Errc::out_of_range);
  }
  EXPECT_EQ(pool_.in_use(), 0U);
}

TEST(Ipv4Pool, SizeOfTheDefaultPool) {
  // core-network.md 7.4: 65 533 addresses are given before one comes back. The address may name
  // any host of the subnet.
  Ipv4Pool pool({{kNet + 0x1234}, 16}, {kNet + 1});
  const uint32_t first = pool.allocate()->addr;
  EXPECT_EQ(first, kNet + 2);
  pool.release({first});
  uint32_t count = 1;
  while (pool.allocate()->addr != first) {
    ++count;
  }
  EXPECT_EQ(count, 65'533U);
}

TEST(Ipv4PoolDeathTest, WrongUse) {
  Ipv4Pool pool({{kNet}, 24}, {kNet + 1});
  EXPECT_DEATH(pool.release({kNet + 9}), "not in use");
  EXPECT_DEATH(Ipv4Pool({{kNet}, 31}, {kNet + 1}), "prefix length");
}

}  // namespace
}  // namespace gstack::core::smf
