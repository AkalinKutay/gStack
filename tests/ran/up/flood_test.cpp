// The real PDCP under load: one UE gets more DL data than the radio can carry, or confirms nothing
// while its keys change over and over.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "common/rt/guard.h"
#include "ran/pdcp/pdcp.h"
#include "tests/ran/up/support.h"

namespace gstack::ran {
namespace {

using namespace test;

class RealPdcp : public testing::Test {
 public:
  ~RealPdcp() override {
    up.reset();
    for (RlcSdu sdu{}; rings->dl_sdu.try_pop(sdu);) {
      BufferPtr::adopt(sdu.sdu);
    }
  }
  RealPdcp(const RealPdcp&) = delete;
  RealPdcp& operator=(const RealPdcp&) = delete;

 protected:
  static constexpr uint32_t kBlocks = 16'384, kLargeBlocks = 512;  // 9.1

  explicit RealPdcp(bool realtime) : clock(realtime ? real : time.clock()) {
    for (const UeKey ue : {kUe, kOtherUe}) {
      GSTACK_ASSERT(rings->up_cmd.try_push(add_session(ue, kSession)));
      UpCommand add = add_drb(ue, kSession, kDrb, 1);
      // ran-protocols.md 4.2; with the real clock a slow machine must not lose anything
      add.drb_config.pdcp.discard_ms = realtime ? kInf16 : uint16_t{150};
      GSTACK_ASSERT(rings->up_cmd.try_push(add));
    }
    run();
  }
  void run() {
    const rt::RtScope scope;
    while (up->run_once()) {
    }
  }
  // As the N3 port does it: without a block the packet is lost.
  bool arrive(UeKey ue, size_t bytes) {
    BufferPtr sdu = (bytes > 2160 ? *large : *packets).try_acquire();
    if (!sdu) {
      return false;
    }
    sdu.set_window(128, static_cast<uint32_t>(bytes));
    n3.deliver(ue, kSession, kQfi, std::move(sdu));
    return true;
  }
  // RLC sends what it has got of the other UE in every slot. That of the first UE stays there, or
  // goes out as well.
  void slot(bool first_one_sends) {
    for (RlcSdu sdu{}; rings->dl_sdu.try_pop(sdu);) {
      const bool first = sdu.bearer.ue == kUe;
      std::vector<BufferPtr>& queue = rlc[first ? 0 : 1];
      queue.push_back(BufferPtr::adopt(sdu.sdu));
      last_sn[first ? 0 : 1] = sdu.pdcp_sn;
      carried += first ? 0U : 1U;
    }
    for (size_t i = 0; i < 2; ++i) {
      const BearerId bearer = Loop::bearer(i == 0 ? kUe : kOtherUe, kDrb, 1);
      if ((i == 1 || first_one_sends) && !rlc[i].empty()) {
        rlc[i].clear();
        report({.type = RlcStatus::Type::Delivered, .bearer = bearer, .value = last_sn[i]});
      }
      uint32_t bytes = 0;
      for (const BufferPtr& sdu : rlc[i]) {
        bytes += static_cast<uint32_t>(sdu.bytes().size());
      }
      report({.type = RlcStatus::Type::TxFill, .bearer = bearer, .value = bytes});
    }
    time.advance_us(500);
    run();
  }
  void report(const RlcStatus& status) { GSTACK_ASSERT(rings->rlc_status.try_push(status)); }

  Time time;
  SlotClock real{SlotClock::Mode::realtime, 1'000'000, 500, 0};
  const SlotClock& clock;
  std::unique_ptr<fakes::Rings> rings = std::make_unique<fakes::Rings>();
  std::unique_ptr<FdNotifier> wake = std::move(FdNotifier::create()).value();
  std::unique_ptr<FdNotifier> ran_cp = std::move(FdNotifier::create()).value();
  Pool packets{2304, kBlocks}, large{9344, kLargeBlocks};
  std::array<std::vector<BufferPtr>, 2> rlc;
  std::array<uint32_t, 2> last_sn{};
  UpEvents events{rings->up_evt, *ran_cp};
  FakeN3 n3{events};
  std::unique_ptr<ISdap> sdap = make_sdap();
  std::unique_ptr<IDrbPdcpFactory> pdcp = make_drb_pdcp_factory(
      PdcpSide::Gnb, {.out = rings->dl_sdu, .packets = *packets, .large_packets = *large});
  std::unique_ptr<RanUp> up = std::move(RanUp::create({.pdcp = *pdcp,
                                                       .sdap = *sdap,
                                                       .n3 = n3,
                                                       .events = events,
                                                       .up_cmd = rings->up_cmd,
                                                       .ul_sdu = rings->ul_sdu,
                                                       .rlc_status = rings->rlc_status,
                                                       .dl_sdu = rings->dl_sdu,
                                                       .wake = *wake,
                                                       .clock = clock}))
                                  .value();
  size_t carried = 0;  // SDUs of the other UE that RLC has got
};

class Flood : public RealPdcp {
 protected:
  Flood() : RealPdcp(false) {}
};

// 120 000 packets/s of 100 bytes are 96 Mb/s; pkt_up would be empty after 137 ms.
TEST_F(Flood, LeavesTheBlocksOfThePoolToTheOthers) {
  size_t lost_first = 0, sent_other = 0, lost_other = 0;
  for (int i = 0; i < 2000; ++i) {
    for (int k = 0; k < 60; ++k) {
      lost_first += arrive(kUe, 100) ? 0U : 1U;
    }
    ++sent_other;
    lost_other += arrive(kOtherUe, 100) ? 0U : 1U;
    slot(false);
  }
  EXPECT_EQ(lost_other, 0U);
  EXPECT_EQ(lost_first, 0U) << "PDCP drops what is too much, not N3";
  slot(false);
  EXPECT_EQ(carried, sent_other);
}

TEST_F(Flood, LeavesTheLargeBlocksToTheOthers) {
  size_t sent_other = 0, lost_other = 0;
  for (int i = 0; i < 2000; ++i) {
    for (int k = 0; k < 4; ++k) {
      arrive(kUe, 9000);
    }
    ++sent_other;
    lost_other += arrive(kOtherUe, 9000) ? 0U : 1U;
    slot(false);
  }
  EXPECT_EQ(lost_other, 0U);
  slot(false);
  EXPECT_EQ(carried, sent_other);
}

// The flood ends: PDCP gives everything back, and the DRB carries data again.
TEST_F(Flood, LeavesNothingBehind) {
  for (int i = 0; i < 500; ++i) {
    for (int k = 0; k < 60; ++k) {
      arrive(kUe, 100);
    }
    slot(false);
  }
  for (int i = 0; i < 1000; ++i) {
    slot(true);
  }
  EXPECT_EQ(packets.drain().size(), kBlocks);
  ASSERT_TRUE(arrive(kUe, 100));
  run();
  RlcSdu sdu{};
  ASSERT_TRUE(rings->dl_sdu.try_pop(sdu));
  EXPECT_EQ(sdu.bearer.ue, kUe);
  BufferPtr::adopt(sdu.sdu);
}

// Two DRBs of a UE under its limit for integrity protection (6.7), one with small packets, one with
// large ones. Both have more than may go.
class IntegrityLimit : public Flood, public testing::WithParamInterface<uint32_t> {
 protected:
  static constexpr std::array<size_t, 2> kSizes{200, 1300};

  IntegrityLimit() {
    for (DrbId drb = 2; drb <= 3; ++drb) {
      UpCommand add = add_drb(kUe, kSession, drb, drb, true);
      add.drb_config.sdap.qfi_mask = uint64_t{1} << drb;
      GSTACK_ASSERT(rings->up_cmd.try_push(add));
    }
    UpCommand limit = command(UpCommand::Type::SetUeLimits, kUe);
    limit.integrity_max_kbps_dl = GetParam();
    GSTACK_ASSERT(rings->up_cmd.try_push(limit));
    run();
  }
  void fill(size_t i) {
    for (; waiting[i] < 100; ++waiting[i]) {
      BufferPtr sdu = (*packets).try_acquire();
      ASSERT_TRUE(sdu);
      sdu.set_window(128, static_cast<uint32_t>(kSizes[i]));
      n3.deliver(kUe, kSession, static_cast<Qfi>(i + 2), std::move(sdu));
    }
  }

  std::array<size_t, 2> waiting{}, sent{};
};

TEST_P(IntegrityLimit, SmallPacketsDoNotStarveLargeOnes) {
  constexpr int kSeconds = 20;
  for (int slot = 0; slot < 2000 * kSeconds; ++slot) {
    fill(0);
    fill(1);
    run();
    std::array<std::optional<uint32_t>, 2> delivered;
    for (RlcSdu sdu{}; rings->dl_sdu.try_pop(sdu);) {
      const auto i = static_cast<size_t>(sdu.bearer.lcid - drb_lcid(2));
      sent.at(i) += BufferPtr::adopt(sdu.sdu).bytes().size();
      --waiting.at(i);
      delivered.at(i) = sdu.pdcp_sn;
    }
    for (size_t i = 0; i < 2; ++i) {
      if (delivered[i]) {
        const auto drb = static_cast<DrbId>(i + 2);
        report({.type = RlcStatus::Type::Delivered,
                .bearer = Loop::bearer(kUe, drb, drb),
                .value = *delivered[i]});
      }
    }
    time.advance_us(500);
  }
  const double all = static_cast<double>(sent[0] + sent[1]);
  const double allowed = GetParam() * 125.0 * kSeconds;
  EXPECT_GE(all, allowed * 0.99);
  EXPECT_LE(all, allowed + std::max(9007.0, GetParam() * 2.5) + 9007);
  EXPECT_GE(static_cast<double>(sent[0]), 0.4 * all);
  EXPECT_GE(static_cast<double>(sent[1]), 0.4 * all);
}
INSTANTIATE_TEST_SUITE_P(Kbps, IntegrityLimit, testing::Values(64, 1000));

class ManyKeys : public RealPdcp {
 protected:
  ManyKeys() : RealPdcp(true) {}

  void change_keys() {
    ++epoch;
    GSTACK_ASSERT(rings->up_cmd.try_push(reestablish(add_drb(kUe, kSession, kDrb, 1), epoch)));
    const BearerId bearer = Loop::bearer(kUe, kDrb, epoch);
    report({.type = RlcStatus::Type::Barrier, .bearer = bearer, .value = 0});
    GSTACK_ASSERT(rings->ul_sdu.try_push({.bearer = bearer, .sdu = {}, .barrier = true}));
  }
  // RLC sends all that it gets and is never told that it has arrived.
  size_t take() {
    size_t pdus = 0;
    for (RlcSdu sdu{}; rings->dl_sdu.try_pop(sdu); ++pdus) {
      BufferPtr::adopt(sdu.sdu);
      EXPECT_EQ(sdu.bearer.epoch, epoch);
    }
    report({.type = RlcStatus::Type::TxFill, .bearer = Loop::bearer(kUe, kDrb, epoch), .value = 0});
    return pdus;
  }

  uint16_t epoch = 1;
};

// Every epoch ends before all SDUs have its keys, so PDCP has to free a set of keys before it can
// send again. ran-up must not go to sleep over that.
TEST_F(ManyKeys, DataGoOnAsSoonAsTheKeysAreFree) {
  constexpr size_t kSdus = 4000;  // below the share of a DRB
  for (size_t i = 0; i < kSdus; ++i) {
    ASSERT_TRUE(arrive(kUe, 1400));
  }
  for (size_t sent = 0; sent < kSdus;) {
    run();
    const size_t more = take();
    ASSERT_NE(more, 0U);
    sent += more;
  }
  for (const size_t reach : {3000U, 2200U, 1500U, 800U, 300U, 0U}) {
    change_keys();
    for (size_t sent = 0; sent <= reach;) {
      run();
      const size_t more = take();
      ASSERT_NE(more, 0U) << "epoch " << epoch << " after " << sent;
      sent += more;
    }
  }
}

}  // namespace
}  // namespace gstack::ran
