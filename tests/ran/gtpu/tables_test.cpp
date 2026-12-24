// The tables of the N3 port against plain models.

#include <gtest/gtest.h>

#include <map>
#include <random>
#include <utility>
#include <vector>

#include "ran/gtpu/path_table.h"
#include "ran/gtpu/tunnel_table.h"
#include "tests/ran/gtpu/support.h"

namespace gstack::ran::n3 {
namespace {

using test::ip;

TEST(TunnelTable, AgreesWithAModel) {
  constexpr size_t kCapacity = 512;
  TunnelTable table(kCapacity);
  std::map<std::pair<uint16_t, PduSessionId>, Tunnel> model;  // by UE index and session
  std::map<uint32_t, std::pair<uint16_t, PduSessionId>> by_teid;
  std::mt19937 random(1);
  const auto below = [&](uint32_t n) { return static_cast<uint32_t>(random() % n); };

  size_t most = 0;
  for (int step = 0; step < 200'000; ++step) {
    const auto index = static_cast<uint16_t>(below(kMaxUe));
    const auto session = static_cast<PduSessionId>(below(20) == 0 ? 255 : below(24));
    const UeKey ue{UeIndex{index}, static_cast<uint16_t>(below(2))};
    // An index of (UE, session) in the lower 20 bits; few generations, so that they come back.
    const uint32_t teid = (1 + below(3)) << 20 | uint32_t{index} << 8 | session;
    const auto known = model.find({index, session});

    if (known == model.end()) {
      EXPECT_EQ(table.find(ue, session), nullptr);
      EXPECT_EQ(table.full(), model.size() == kCapacity);
      if (!table.full()) {
        const Tunnel tunnel{
            .ue = ue,
            .session = session,
            .error_reported = false,
            .path = 0,
            .dl_teid = teid,
            .ul = {.peer = ip("127.0.0.1"), .teid = static_cast<uint32_t>(random())}};
        table.add(tunnel);
        model[{index, session}] = tunnel;
        by_teid[teid] = {index, session};
      }
    } else {
      const Tunnel& tunnel = known->second;
      Tunnel* const found = table.find(tunnel.ue, session);
      ASSERT_NE(found, nullptr);
      ASSERT_EQ(found->dl_teid, tunnel.dl_teid);
      const UeKey other{tunnel.ue.index, static_cast<uint16_t>(tunnel.ue.generation + 1)};
      ASSERT_EQ(table.find(other, session), nullptr);

      const TunnelTable::DlMatch match = table.find_dl(teid);
      if (teid == tunnel.dl_teid) {
        ASSERT_EQ(match.tunnel, found);
      } else {
        ASSERT_EQ(match.tunnel, nullptr);
        ASSERT_TRUE(match.old_generation);
      }
      if (below(3) == 0) {
        by_teid.erase(tunnel.dl_teid);
        table.remove(*found);
        model.erase(known);
        ASSERT_EQ(table.find_dl(teid).tunnel, nullptr);
        ASSERT_FALSE(table.find_dl(teid).old_generation);
      }
    }
    most = std::max(most, model.size());
  }
  EXPECT_GT(most, 400U);
  for (const auto& [teid, key] : by_teid) {
    const Tunnel* const tunnel = table.find_dl(teid).tunnel;
    ASSERT_NE(tunnel, nullptr);
    EXPECT_EQ(tunnel->session, key.second);
    EXPECT_EQ(tunnel->ue.index, UeIndex{key.first});
  }
}

// The layout of the index is up to ran-cp: any 512 different TEIDs will do.
TEST(TunnelTable, TakesAnyTeids) {
  TunnelTable table(kMaxUe * 16);
  std::mt19937 random(2);
  std::vector<uint32_t> teids;
  for (uint32_t i = 0; i < kMaxUe * 16; ++i) {
    // Neighbours, the same index in every generation, and random numbers
    const uint32_t teid = i < 170   ? i + 1
                          : i < 340 ? (i << 20 | 0xFFFFF)
                                    : static_cast<uint32_t>(random()) | 1U << 31;
    teids.push_back(teid);
    table.add({.ue = {UeIndex{static_cast<uint16_t>(i / 16)}, 1},
               .session = static_cast<PduSessionId>(i % 16),
               .error_reported = false,
               .path = 0,
               .dl_teid = teid,
               .ul = {}});
  }
  EXPECT_TRUE(table.full());
  for (uint32_t i = 0; i < teids.size(); ++i) {
    const Tunnel* const tunnel = table.find_dl(teids[i]).tunnel;
    ASSERT_NE(tunnel, nullptr) << i;
    EXPECT_EQ(static_cast<uint32_t>(tunnel->ue.index) * 16 + tunnel->session, i);
  }
}

constexpr PathTable::Timing kTiming{
    .interval_us = 60'000'000, .response_us = 3'000'000, .requests = 5};

IpAddress upf(uint8_t number) {
  IpAddress out = ip("10.0.0.0");
  out.bytes[3] = number;
  return out;
}

TEST(PathTable, KeepsOnePathPerUpf) {
  PathTable paths(3, 2152, kTiming);
  const uint16_t first = paths.acquire(upf(1)), second = paths.acquire(upf(2));
  EXPECT_NE(first, second);
  EXPECT_EQ(paths.acquire(upf(1)), first);
  EXPECT_EQ(paths.address(second).text(), "10.0.0.2");
  EXPECT_EQ(paths.size(), 2U);
}

// With more UPFs than room, the unused path that was asked longest ago makes place.
TEST(PathTable, ReusesTheOldestUnusedPath) {
  using Due = PathTable::Due;
  PathTable paths(3, 2152, kTiming);
  std::vector<uint16_t> ids;
  for (uint8_t i = 1; i <= 3; ++i) {
    ids.push_back(paths.acquire(upf(i)));
  }
  EXPECT_EQ(paths.tick(ids[1], 10), Due::echo_request);
  EXPECT_EQ(paths.tick(ids[0], 20), Due::echo_request);
  EXPECT_EQ(paths.tick(ids[2], 5), Due::echo_request);
  paths.release(ids[0]);
  paths.release(ids[1]);  // the third one stays in use

  const uint16_t fourth = paths.acquire(upf(4));
  EXPECT_EQ(fourth, ids[1]);
  EXPECT_EQ(paths.address(fourth).text(), "10.0.0.4");
  EXPECT_EQ(paths.tick(fourth, 30), Due::echo_request);  // a new path, at once
  EXPECT_FALSE(paths.on_echo_response(upf(2), paths.sequence(fourth)));
  EXPECT_TRUE(paths.on_echo_response(upf(4), paths.sequence(fourth)));

  EXPECT_EQ(paths.acquire(upf(1)), ids[0]);
  EXPECT_EQ(paths.tick(ids[0], 60'000'019), Due::nothing);
  EXPECT_EQ(paths.tick(ids[0], 60'000'020), Due::echo_request);
}

}  // namespace
}  // namespace gstack::ran::n3
