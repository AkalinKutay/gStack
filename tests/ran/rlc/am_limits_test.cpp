#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <utility>
#include <vector>

#include "common/buffer/pool.h"
#include "common/rt/guard.h"
#include "common/time/slot_point.h"
#include "ran/api/interfaces.h"
#include "ran/rlc/am_pdu.h"
#include "ran/rlc/am_rx.h"
#include "ran/rlc/block_shares.h"
#include "ran/rlc/rlc_factory.h"
#include "ran/rlc/status_budget.h"
#include "tests/ran/rlc/am_test_bench.h"

// What the bearers of a UE that means harm may cost the slot and the other UEs.
namespace gstack::ran {
namespace {

class AmLimits : public testing::Test {
 protected:
  struct Sink final : IRlcSink {
    bool on_sdu(const RlcRxSdu& sdu) noexcept override {
      BufferPtr buffer = BufferPtr::adopt(sdu.sdu);
      ++sdus;
      bytes += buffer.bytes().size();
      if (keeps) {
        const rt::RtExemption exempt;
        kept.push_back(std::move(buffer));
      }
      return true;
    }
    bool on_status(const RlcStatus&) noexcept override { return true; }
    void on_max_retx(const BearerId&) noexcept override {}
    size_t sdus = 0, bytes = 0;
    bool keeps = false;  // as PDCP does while an SDU before them is missing
    std::vector<BufferPtr> kept;
  };

  IRlcEntity* open(uint16_t ue, Lcid lcid, const RlcConfig& config) {
    IRlcEntity* rlc = nullptr;
    {
      const rt::RtScope scope;
      rlc = factory.open({.ue = {UeIndex{ue}, 1}, .lcid = lcid, .epoch = 0}, config, sinks.at(ue));
    }
    all.push_back(rlc);
    return rlc;
  }
  void receive(IRlcEntity& rlc, const Bytes& pdu) {
    const BufferPtr block = air->try_acquire();
    std::copy(pdu.begin(), pdu.end(), block.bytes().begin());
    const BufferView view(block, 0, static_cast<uint32_t>(pdu.size()));
    const rt::RtScope scope;
    rlc.on_pdu(view, slot);
  }
  void push(IRlcEntity& rlc, uint32_t bytes) {
    BufferPtr block = data->try_acquire();
    block.set_window(0, bytes);
    const rt::RtScope scope;
    rlc.push_sdu({.bearer = {}, .sdu = block.release(), .pdcp_sn = 0, .arrival_us = 0});
  }
  void tick(int slots = 1) {
    for (int i = 0; i < slots; ++i) {
      slot = slot + 1;
      const rt::RtScope scope;
      for (IRlcEntity* rlc : all) {
        rlc->tick(slot);
      }
    }
  }
  Bytes pull(IRlcEntity& rlc, size_t room = 10'000) {
    Bytes out(room);
    size_t size = 0;
    {
      const rt::RtScope scope;
      size = rlc.pull_pdu(out, slot);
    }
    out.resize(size);
    return out;
  }
  uint32_t pending(const IRlcEntity& rlc) const {
    const rt::RtScope scope;
    return rlc.pending_bytes(slot);
  }
  static bool is_status(const Bytes& pdu) { return !pdu.empty() && (pdu[0] & 0x80) == 0; }

  // SDUs in two parts each, one after the other. The sink keeps them.
  void complete_and_keep(uint16_t ue, IRlcEntity& rlc, uint32_t n, size_t part_bytes) {
    sinks.at(ue).keeps = true;
    for (uint32_t sn = 0; sn < n; ++sn) {
      receive(rlc, amd(18, {.sn = sn, .last = false}, Bytes(part_bytes)));
      receive(rlc, amd(18, {.sn = sn, .so = static_cast<uint32_t>(part_bytes)}, Bytes(part_bytes)));
    }
  }

  // The peer sends every other SDU only: the longest report there is.
  void every_other_sdu(IRlcEntity& rlc) {
    for (uint32_t sn = 1; sn < 1500; sn += 2) {
      receive(rlc, amd(18, {.sn = sn}, Bytes(1)));
    }
  }

  static constexpr RlcSizes kSizes{.entities = kMaxUe * kMaxLc, .am_window = 64, .dl_sdus = 64};
  TestPool small{"small", 2304, kSizes.assembly_blocks},
      large{"large", 9344, kSizes.assembly_large_blocks}, air{"air", 16384, 2},
      data{"data", 256, 64};
  RlcFactory factory{kSizes, *small, *large};
  std::array<Sink, kMaxUe> sinks;
  std::vector<IRlcEntity*> all;
  SlotPoint slot = slot_point(kSlotPointPeriod - 40);
};

// --- The time of the slot -----------------------------------------------------------------------

// The receiving side alone, to see the work that a report has cost.
class ReportWork : public testing::Test {
 protected:
  ReportWork() {
    rx->open({.small = &small_shares, .large = &large_shares, .ue = UeIndex{0}}, budget,
             drb_config());
  }
  void receive(const Bytes& pdu) {
    BufferPtr block = air->try_acquire();
    std::copy(pdu.begin(), pdu.end(), block.bytes().begin());
    rx->on_data_pdu(BufferView(block, 0, static_cast<uint32_t>(pdu.size())),
                    rlc::read_amd_header(pdu, 18).value(), slot, kBearer, sink);
  }
  void tick(int slots) {
    for (int i = 0; i < slots; ++i) {
      slot = slot + 1;
      rx->tick(slot);
    }
  }
  Bytes pull(size_t room = 10'000) {
    Bytes out(room);
    out.resize(rx->pull_status(out, slot));
    return out;
  }

  fakes::FakeRan ran;
  fakes::FakeRlcSink sink{ran};
  TestPool air{"air", 256, 2}, small{"small", 2304, 1}, large{"large", 9344, 1};
  rlc::BlockShares small_shares{*small, 1}, large_shares{*large, 1};
  rlc::StatusBudget budget;
  std::unique_ptr<rlc::AmRx> rx = std::make_unique<rlc::AmRx>();
  SlotPoint slot = slot_point(100);
};

constexpr uint32_t kWindowWords = 131'072 / 64;

// Only the last SDU of the window is here. 2048 bytes hold 511 NACKs with a range of 255 SDUs.
TEST_F(ReportWork, LongGapIsSearchedOnce) {
  receive(amd(18, {.sn = 131'071}, Bytes(1)));
  tick(70);
  EXPECT_EQ(rx->status_bytes(slot), 3U + 511 * 4);
  const uint32_t work = budget.work_in_slot();
  EXPECT_LE(work, 3 + 511 * 4 + kWindowWords);
  std::vector<NackFields> nacks;
  for (uint32_t i = 0; i < 511; ++i) {
    nacks.push_back({.sn = i * 255, .range = 255});
  }
  EXPECT_EQ(pull(), status(18, 511 * 255, nacks));
  EXPECT_EQ(budget.work_in_slot(), work) << "the PDU was there already";
}

TEST_F(ReportWork, ReportStaysUntilSomethingElseIsMissing) {
  receive(amd(18, {.sn = 0}, Bytes(1)));
  receive(amd(18, {.sn = 9}, Bytes(1)));
  tick(70);
  EXPECT_EQ(rx->status_bytes(slot), 7U);
  budget.spend(rlc::StatusBudget::kWorkPerSlot);  // other bearers
  EXPECT_EQ(rx->status_bytes(slot), 7U);
  EXPECT_EQ(pull(6), status(18, 1)) << "no room for the NACK";
  tick(20);
  uint64_t other = 0;
  EXPECT_TRUE(budget.admit(other, slot));
  budget.spend(rlc::StatusBudget::kWorkPerSlot);
  receive(amd(18, {.sn = 0, .poll = true}, Bytes(1)));
  EXPECT_EQ(pull(), status(18, 10, {{.sn = 1, .range = 8}}));
  tick(20);
  EXPECT_TRUE(budget.admit(other, slot));
  budget.spend(rlc::StatusBudget::kWorkPerSlot);
  receive(amd(18, {.sn = 1, .poll = true}, Bytes(1)));
  EXPECT_EQ(pull(), Bytes{});
  tick(1);
  EXPECT_EQ(pull(), status(18, 10, {{.sn = 2, .range = 7}}));
}

TEST(StatusBudget, FirstTurnsComeBeforeSecondOnes) {
  rlc::StatusBudget budget;
  uint64_t a = 0, b = 0, c = 0, gone = 0;
  const auto make = [&](uint64_t& bearer, uint32_t slot, uint32_t work) {
    const bool admitted = budget.admit(bearer, slot_point(slot));
    if (admitted) {
      budget.spend(work);
    }
    return admitted;
  };
  constexpr uint32_t kAll = rlc::StatusBudget::kWorkPerSlot;
  // As long as nobody has to wait, a bearer may make several reports in a slot.
  EXPECT_TRUE(make(a, 0, 100));
  EXPECT_TRUE(make(a, 0, 100));
  EXPECT_TRUE(make(b, 0, kAll));
  EXPECT_FALSE(make(a, 0, 100));
  EXPECT_FALSE(make(c, 0, 100));
  EXPECT_FALSE(make(gone, 0, 100));
  // c comes first now, and gone, which does not ask again, holds up nobody.
  EXPECT_FALSE(make(a, 1, kAll));
  EXPECT_FALSE(make(b, 1, kAll));
  EXPECT_TRUE(make(c, 1, kAll));
  EXPECT_TRUE(make(a, 2, kAll));
  EXPECT_FALSE(make(b, 2, kAll));
  EXPECT_FALSE(make(a, 3, kAll));
  EXPECT_TRUE(make(b, 3, kAll));
  EXPECT_FALSE(make(c, 3, kAll));
}

TEST_F(AmLimits, ReportsOfAllBearersShareTheSlot) {
  constexpr int kDrbs = 16;
  for (int i = 0; i < kDrbs; ++i) {
    every_other_sdu(*open(0, drb_lcid(static_cast<DrbId>(i + 1)), drb_config()));
  }
  tick(140);  // t-Reassembly runs out for the second time
  int left = kDrbs;
  for (int slots = 0; slots < 16 && left > 0; ++slots) {
    std::vector<IRlcEntity*> asked;
    for (IRlcEntity* rlc : all) {
      if (pending(*rlc) != 0) {
        asked.push_back(rlc);
      }
    }
    EXPECT_GE(asked.size(), 1U);
    EXPECT_LE(asked.size(), 4U) << "2 kB of NACKs each";
    for (IRlcEntity* rlc : asked) {
      const Bytes report = pull(*rlc);
      EXPECT_TRUE(is_status(report));
      EXPECT_GT(report.size(), 2000U);
      --left;
    }
    tick();
  }
  EXPECT_EQ(left, 0) << "every bearer has its turn";
}

// Every report changes in every slot, and MAC asks the bearers in the same order each time.
TEST_F(AmLimits, NoBearerWaitsForever) {
  constexpr int kDrbs = 16;
  RlcConfig config = drb_config();
  config.t_status_prohibit_ms = 0;
  for (int i = 0; i < kDrbs; ++i) {
    every_other_sdu(*open(0, drb_lcid(static_cast<DrbId>(i + 1)), config));
  }
  IRlcEntity* const other = open(1, 1, srb_config());
  tick(140);
  std::vector<int> reports(all.size(), 0);
  int waited = 0;
  for (uint32_t i = 0; i < 160; ++i) {
    for (int k = 0; k < kDrbs; ++k) {
      receive(*all[static_cast<size_t>(k)], amd(18, {.sn = 2000 + i}, Bytes(1)));
      receive(*all[static_cast<size_t>(k)], amd(18, {.sn = 1, .poll = true}, Bytes(1)));
    }
    receive(*other, amd(12, {.sn = i, .poll = true}, Bytes(1)));
    for (size_t k = 0; k < all.size(); ++k) {
      if (pending(*all[k]) != 0) {
        EXPECT_TRUE(is_status(pull(*all[k])));
        ++reports[k];
        waited = all[k] == other ? 0 : waited;
      } else if (all[k] == other) {
        ++waited;
        EXPECT_LE(waited, 16) << "8 ms";
      }
    }
    tick();
  }
  const auto [least, most] = std::minmax_element(reports.begin(), reports.end() - 1);
  EXPECT_GE(*least, 10);
  EXPECT_LE(*most - *least, 1);
}

TEST_F(AmLimits, DataGoesOnWhileTheReportWaits) {
  for (int i = 0; i < 16; ++i) {
    every_other_sdu(*open(0, drb_lcid(static_cast<DrbId>(i + 1)), drb_config()));
  }
  tick(140);
  for (IRlcEntity* rlc : all) {
    push(*rlc, 100);
  }
  size_t reports = 0, waiting = 0;
  for (IRlcEntity* rlc : all) {
    if (pending(*rlc) == 103) {
      ++waiting;
      EXPECT_EQ(pull(*rlc).size(), 103U);
      EXPECT_TRUE(pull(*rlc).empty());
    } else {
      ++reports;
      EXPECT_TRUE(is_status(pull(*rlc)));
    }
  }
  EXPECT_GE(reports, 1U);
  EXPECT_GE(waiting, 12U);
}

// --- Blocks for SDUs in parts -------------------------------------------------------------------

// A byte at 3000 needs a large block, and the SDU never becomes complete.
TEST_F(AmLimits, OtherUesGetLargeBlocks) {
  for (const Lcid lcid : {Lcid{1}, Lcid{2}}) {
    IRlcEntity* const rlc = open(0, lcid, srb_config());
    for (uint32_t sn = 0; sn < 64; ++sn) {
      receive(*rlc, amd(12, {.sn = sn, .so = 3000, .last = false}, Bytes(1)));
    }
  }
  IRlcEntity* const other = open(1, 1, srb_config());
  receive(*other, amd(12, {.sn = 0, .last = false}, Bytes(2200)));
  receive(*other, amd(12, {.sn = 0, .so = 2200}, Bytes(1800)));
  EXPECT_EQ(sinks[1].bytes, 4000U);
}

TEST_F(AmLimits, AUeHoldsHalfOfTheLargeBlocks) {
  for (Lcid lcid = 1; lcid <= 5; ++lcid) {
    IRlcEntity* const rlc = open(0, lcid, drb_config());
    for (uint32_t sn = 0; sn < 64; ++sn) {
      receive(*rlc, amd(18, {.sn = sn, .so = 3000, .last = false}, Bytes(1)));
    }
  }
  EXPECT_EQ(large.used_blocks(), 64U);
  EXPECT_EQ(small.used_blocks(), 0U);
}

// ran-protocols.md 9.3: PDCP keeps 128 blocks for as long as t-Reordering runs.
TEST_F(AmLimits, OtherUesGetLargeBlocksWhileCompleteSdusWait) {
  complete_and_keep(0, *open(0, 4, drb_config()), 128, 1500);
  EXPECT_EQ(sinks[0].kept.size(), 128U);
  EXPECT_EQ(large.used_blocks(), 128U);
  IRlcEntity* const other = open(1, 1, srb_config());
  receive(*other, amd(12, {.sn = 0, .last = false}, Bytes(2200)));
  receive(*other, amd(12, {.sn = 0, .so = 2200}, Bytes(1800)));
  EXPECT_EQ(sinks[1].bytes, 4000U);
}

// Two UEs have taken all small blocks that are not set aside, and a third one its own. Its SDUs of
// 20 bytes must not go into large blocks: complete ones are in no share, and here nobody takes
// them.
TEST_F(AmLimits, SmallSdusTakeNoLargeBlocks) {
  for (uint16_t ue = 0; ue < 3; ++ue) {
    for (Lcid lcid = 1; lcid <= kMaxLc; ++lcid) {
      IRlcEntity* const rlc = open(ue, lcid, drb_config());
      for (uint32_t sn = 0; sn < 64; ++sn) {
        receive(*rlc, amd(18, {.sn = sn, .so = 10, .last = false}, Bytes(1)));
      }
    }
  }
  EXPECT_EQ(small.used_blocks(), 2048U + 3 * 64);
  complete_and_keep(2, *open(2, 20, drb_config()), 500, 10);
  EXPECT_EQ(large.used_blocks(), 0U);
  IRlcEntity* const other = open(3, 1, srb_config());
  receive(*other, amd(12, {.sn = 0, .last = false}, Bytes(2200)));
  receive(*other, amd(12, {.sn = 0, .so = 2200}, Bytes(1800)));
  EXPECT_EQ(sinks[3].bytes, 4000U);
}

// All blocks that are there for complete SDUs are in use, and all UEs but the last one take what
// they can get of both sizes.
TEST_F(AmLimits, EveryUeFindsThePartSetAsideForIt) {
  constexpr uint32_t kLarge = kSizes.assembly_large_blocks - kSizes.assembly_large_share;
  constexpr uint32_t kSmall = kSizes.assembly_blocks - kSizes.assembly_share;
  complete_and_keep(0, *open(0, 33, drb_config()), kLarge, 1500);
  complete_and_keep(0, *open(0, 34, drb_config()), kSmall, 10);
  EXPECT_EQ(large.used_blocks(), kLarge);
  EXPECT_EQ(small.used_blocks(), kSmall);
  for (uint16_t ue = 0; ue + 1U < kMaxUe; ++ue) {
    for (Lcid lcid = 1; lcid <= kMaxLc; ++lcid) {
      IRlcEntity* const rlc = open(ue, lcid, drb_config());
      for (uint32_t sn = 0; sn < 64; ++sn) {
        receive(*rlc, amd(18, {.sn = sn, .so = sn < 32 ? 10U : 3000U, .last = false}, Bytes(1)));
      }
    }
  }
  EXPECT_EQ(large.free_blocks(), 2U);
  EXPECT_EQ(small.free_blocks(), 64U);
  const auto last_ue = static_cast<uint16_t>(kMaxUe - 1);
  for (const Lcid lcid : {Lcid{1}, Lcid{2}}) {
    receive(*open(last_ue, lcid, srb_config()), amd(12, {.sn = 0, .so = 3000}, Bytes(1000)));
  }
  for (IRlcEntity* rlc : {all.end()[-2], all.end()[-1]}) {
    receive(*rlc, amd(12, {.sn = 0, .last = false}, Bytes(3000)));
  }
  EXPECT_EQ(sinks[last_ue].bytes, 8000U);
}

// The window hangs at SN 0, and the UE has its share. Of the SDUs behind it, only one with a large
// block helps.
TEST_F(AmLimits, TheLastSduWithALargeBlockMakesRoom) {
  IRlcEntity* const rlc = open(0, 1, srb_config());
  for (uint32_t sn = 1; sn <= 63; ++sn) {
    receive(*rlc, amd(12, {.sn = sn, .so = sn <= 60 ? 3000U : 10U, .last = false}, Bytes(1)));
  }
  IRlcEntity* const second = open(0, 2, srb_config());
  for (uint32_t sn = 1; sn <= 5; ++sn) {  // the last one finds no block and gives up none
    receive(*second, amd(12, {.sn = sn, .so = 3000, .last = false}, Bytes(1)));
  }
  EXPECT_EQ(large.used_blocks(), 64U);
  EXPECT_EQ(small.used_blocks(), 3U);
  receive(*rlc, amd(12, {.sn = 0, .so = 3000}, Bytes(1000)));
  EXPECT_EQ(large.used_blocks(), 64U);
  EXPECT_EQ(small.used_blocks(), 3U);
  receive(*rlc, amd(12, {.sn = 0, .last = false}, Bytes(3000)));
  EXPECT_EQ(sinks[0].bytes, 4000U);
  // 60 has to come again as a whole, 61 to 63 have kept their byte.
  tick(140);
  const Bytes report = pull(*rlc);
  std::vector<NackFields> nacks;
  for (uint32_t sn = 1; sn <= 63; ++sn) {
    const int at = sn < 60 ? 3000 : 10;
    if (sn == 60) {
      nacks.push_back({.sn = sn});
      continue;
    }
    nacks.push_back({.sn = sn, .so_start = 0, .so_end = at - 1});
    nacks.push_back({.sn = sn, .so_start = at + 1, .so_end = 0xFFFF});
  }
  EXPECT_EQ(report, status(12, 64, nacks));
}

// The 65th SDU takes the place of the last one, with its block or with one that is right for it.
TEST_F(AmLimits, NewSduTakesOverTheBlockOfTheLastOne) {
  IRlcEntity* const rlc = open(0, 1, srb_config());
  const auto expect_used = [&](size_t small_blocks, size_t large_blocks) {
    EXPECT_EQ(small.used_blocks(), small_blocks);
    EXPECT_EQ(large.used_blocks(), large_blocks);
  };
  for (uint32_t sn = 10; sn < 74; ++sn) {
    receive(*rlc, amd(12, {.sn = sn, .so = sn == 72 ? 3000U : 100U, .last = false}, Bytes(1)));
  }
  expect_used(63, 1);
  receive(*rlc, amd(12, {.sn = 4, .so = 100, .last = false}, Bytes(1)));  // from 73
  expect_used(63, 1);
  receive(*rlc, amd(12, {.sn = 3, .so = 100, .last = false}, Bytes(1)));  // from 72, too large
  expect_used(64, 0);
  receive(*rlc, amd(12, {.sn = 2, .so = 3000, .last = false}, Bytes(1)));  // from 71, too small
  expect_used(63, 1);
  receive(*rlc, amd(12, {.sn = 1, .so = 9400, .last = false}, Bytes(1)));  // from 70, for nothing
  expect_used(62, 1);
  EXPECT_EQ(sinks[0].sdus, 0U);
  for (const uint32_t sn : {2U, 3U, 4U}) {
    const uint32_t bytes = sn == 2 ? 3001 : 101;
    receive(*rlc, amd(12, {.sn = sn, .last = false}, Bytes(bytes - 1)));
    receive(*rlc, amd(12, {.sn = sn, .so = bytes}, Bytes(9)));
  }
  EXPECT_EQ(sinks[0].sdus, 3U);
  EXPECT_EQ(sinks[0].bytes, 3010U + 110 + 110);
  expect_used(60, 0);
}

TEST_F(AmLimits, BlocksComeBackIntoTheShare) {
  IRlcEntity* const rlc = open(0, 1, srb_config());
  const auto hold = [&](uint32_t first, uint32_t n) {
    for (uint32_t sn = first; sn < first + n; ++sn) {
      receive(*rlc, amd(12, {.sn = sn, .so = 3000}, Bytes(100)));
    }
  };
  for (uint32_t round = 0; round < 3; ++round) {
    hold(64 * round, 64);
    EXPECT_EQ(large.used_blocks(), 64U);
    for (uint32_t sn = 64 * round; sn < 64 * (round + 1); ++sn) {
      receive(*rlc, amd(12, {.sn = sn, .last = false}, Bytes(3000)));
    }
    EXPECT_EQ(sinks[0].sdus, 64U * (round + 1));
    EXPECT_EQ(large.used_blocks(), 0U);
  }
  for (uint16_t epoch = 1; epoch <= 3; ++epoch) {
    hold(epoch == 1 ? 192 : 0, 64);
    EXPECT_EQ(large.used_blocks(), 64U);
    const rt::RtScope scope;
    rlc->reestablish(epoch);
  }
  EXPECT_EQ(large.used_blocks(), 0U);
}

}  // namespace
}  // namespace gstack::ran
