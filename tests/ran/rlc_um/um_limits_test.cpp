#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "common/rt/guard.h"
#include "ran/rlc/rlc_factory.h"
#include "tests/ran/fakes/fake_ran.h"
#include "tests/ran/fakes/fake_rlc.h"
#include "tests/ran/rlc_um/um_test_bench.h"

// UM entities beside the AM entities of the same factory: they share the blocks for SDUs in parts
// and the records of the DL SDUs (ran-protocols.md 3.5, 10.4).
namespace gstack::ran {
namespace {

RlcConfig am_config() {
  return {.mode = RlcConfig::Mode::Am,
          .sn_bits = 18,
          .t_poll_retransmit_ms = 45,
          .poll_pdu = 64,
          .poll_byte = 500'000,
          .max_retx_threshold = 32,
          .t_reassembly_ms = 35,
          .t_status_prohibit_ms = 10,
          .discard_ms = kInf16};
}

class UmLimits : public testing::Test {
 protected:
  static constexpr RlcSizes kSizes{.am_window = 64, .dl_sdus = 64};

  IRlcEntity* open(uint16_t ue, Lcid lcid, const RlcConfig& config) {
    const rt::RtScope scope;
    return factory.open({.ue = {UeIndex{ue}, 1}, .lcid = lcid, .epoch = 0}, config, sink);
  }
  void close(IRlcEntity* rlc) {
    const rt::RtScope scope;
    factory.close(rlc);
  }
  void receive(IRlcEntity& rlc, const Bytes& pdu) {
    const BufferPtr block = air->try_acquire();
    std::copy(pdu.begin(), pdu.end(), block.bytes().begin());
    const BufferView view(block, 0, static_cast<uint32_t>(pdu.size()));
    const rt::RtScope scope;
    rlc.on_pdu(view, slot_point(0));
  }
  void push(IRlcEntity& rlc) {
    BufferPtr block = data->try_acquire();
    ASSERT_TRUE(block);
    block.set_window(0, 100);
    const rt::RtScope scope;
    rlc.push_sdu({.bearer = {}, .sdu = block.release(), .pdcp_sn = 0, .arrival_us = 0});
  }
  // The first byte of SDU sn, at an offset that needs a large block or not
  static Bytes am_part(uint32_t sn, uint32_t so) {
    return {static_cast<uint8_t>(0xB0 | sn >> 16),
            static_cast<uint8_t>(sn >> 8),
            static_cast<uint8_t>(sn),
            static_cast<uint8_t>(so >> 8),
            static_cast<uint8_t>(so),
            1};
  }

  fakes::FakeRan ran;
  fakes::FakeRlcSink sink{ran};
  TestPool small{"small", 2304, kSizes.assembly_blocks},
      large{"large", 9344, kSizes.assembly_large_blocks}, air{"air", 16384, 2},
      data{"data", 256, 64};
  RlcFactory factory{kSizes, *small, *large};
};

TEST_F(UmLimits, AsManyEntitiesAsDrbs) {
  std::vector<IRlcEntity*> entities;
  for (IRlcEntity* rlc = open(0, 4, um_config(6)); rlc != nullptr; rlc = open(0, 4, um_config(6))) {
    entities.push_back(rlc);
  }
  EXPECT_EQ(entities.size(), kMaxUe * kMaxDrb);
  IRlcEntity* const am = open(0, 5, am_config());
  EXPECT_NE(am, nullptr) << "those are counted apart";
  close(entities[7]);
  EXPECT_EQ(open(0, 6, um_config(12)), entities[7]);
  close(am);
  for (IRlcEntity* rlc : entities) {
    close(rlc);
  }
}

TEST_F(UmLimits, AClosedEntityLeavesNothingToTheNextBearer) {
  IRlcEntity* const first = open(0, 4, um_config(6));
  push(*first);
  push(*first);
  Bytes out(20);
  EXPECT_EQ(first->pull_pdu(out, slot_point(0)), 20U);
  receive(*first, umd(6, {.sn = 2, .so = 5}, Bytes(5)));
  EXPECT_EQ(small.used_blocks(), 1U);
  close(first);
  EXPECT_EQ(small.used_blocks(), 0U);

  IRlcEntity* const second = open(1, 5, um_config(12));
  ASSERT_EQ(second, first);
  EXPECT_EQ(second->pending_bytes(slot_point(0)), 0U);
  EXPECT_EQ(second->head_arrival_us(), std::nullopt);
  second->tick(slot_point(500));
  EXPECT_TRUE(sink.statuses.empty());
  EXPECT_EQ(data.used_blocks(), 0U);
  receive(*second, umd(12, {.sn = 0, .so = 5, .last = true}, Bytes(5)));
  receive(*second, umd(12, {.sn = 0}, Bytes(5)));
  ASSERT_EQ(sink.sdus.size(), 1U);
  EXPECT_EQ(sink.sdus[0].bytes, Bytes(10));
  EXPECT_EQ(sink.sdus[0].bearer.lcid, 5);
  push(*second);
  EXPECT_EQ(second->pull_pdu(out, slot_point(500)), 20U);
  EXPECT_EQ(part(out, 0, 2), (Bytes{0x40, 0x00}));
}

// The rights to DL SDUs are dropped by whoever has a tick.
TEST_F(UmLimits, AmAndUmShareTheRecordsOfSdus) {
  IRlcEntity* const um = open(0, 4, um_config(6));
  IRlcEntity* const am = open(0, 5, am_config());
  for (int i = 0; i < 32; ++i) {
    push(*um);
    push(*am);
  }
  Bytes out(200);
  for (int i = 0; i < 32; ++i) {
    EXPECT_EQ(um->pull_pdu(out, slot_point(0)), 101U);
  }
  EXPECT_EQ(data.used_blocks(), 64U);
  am->tick(slot_point(1));
  EXPECT_EQ(data.used_blocks(), 32U);
  for (int i = 0; i < 32; ++i) {
    push(*um);  // 64 records are enough
  }
}

// One share for the bearers of a UE in both modes, and a part of its own for every UE.
TEST_F(UmLimits, AmAndUmShareTheBlocks) {
  for (uint16_t ue = 0; ue + 1U < kMaxUe; ++ue) {
    for (Lcid lcid = 4; lcid < 20; ++lcid) {
      IRlcEntity* const am = open(ue, lcid, am_config());
      for (uint32_t sn = 0; sn < 64; ++sn) {
        receive(*am, am_part(sn, sn < 32 ? 10 : 3000));
      }
    }
  }
  EXPECT_EQ(small.used_blocks(), 4096U - 64);
  EXPECT_EQ(large.used_blocks(), 128U - 2);

  receive(*open(0, 20, um_config(12)), umd(12, {.sn = 1, .so = 10}, Bytes(5)));
  EXPECT_EQ(small.used_blocks(), 4096U - 64) << "UE 0 has all that it may have";
  EXPECT_EQ(large.used_blocks(), 128U - 2);

  const auto last_ue = static_cast<uint16_t>(kMaxUe - 1);
  IRlcEntity* const um = open(last_ue, 4, um_config(12));
  for (uint32_t sn = 0; sn < 64; ++sn) {
    receive(*um, umd(12, {.sn = sn, .so = sn < 2 ? 3000U : 10U}, Bytes(10)));
  }
  EXPECT_EQ(small.used_blocks(), 4096U - 2);
  EXPECT_EQ(large.used_blocks(), 128U);
  receive(*um, umd(12, {.sn = 0}, Bytes(3000)));
  receive(*um, umd(12, {.sn = 0, .so = 3010, .last = true}, Bytes(10)));
  ASSERT_EQ(sink.sdus.size(), 1U);
  EXPECT_EQ(sink.sdus[0].bytes.size(), 3020U);
}

using UmLimitsDeathTest = UmLimits;

TEST_F(UmLimitsDeathTest, ClosesOnlyWhatIsOpen) {
  IRlcEntity* const rlc = open(0, 4, um_config(6));
  close(rlc);
  EXPECT_DEATH(factory.close(rlc), "not open");
  EXPECT_DEATH(open(0, 4, um_config(18)), "sn_bits");
}

}  // namespace
}  // namespace gstack::ran
