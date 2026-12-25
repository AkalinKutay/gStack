#include <gtest/gtest.h>

#include <algorithm>
#include <vector>

#include "common/rt/guard.h"
#include "ran/mac/sched/policy/priority_policy.h"
#include "ran/mac/sched/policy/token_bucket.h"
#include "ran/mac/sched/policy/traffic.h"
#include "tests/ran/sched/closed_loop.h"

namespace gstack::ran {
namespace {

using test::Flow;
using test::Traffic;

// UEs whose state a test writes down; config points into configs.
class PolicyTest : public testing::Test {
 protected:
  PolicyTest() : configs_(kMaxUe) {}

  UeSchedState& add(const std::vector<Flow>& flows) {
    const auto index = states_.size();
    UeL2Config& config = configs_.at(index);
    config = {};
    for (const Flow& flow : flows) {
      config.channels.push_back(flow.channel);
    }
    UeSchedState state{};
    state.ue = {UeIndex{static_cast<uint16_t>(index)}, 1};
    state.config = &config;
    state.ambr_dl_tokens = state.ambr_ul_tokens = 1'000'000;
    for (const LogicalChannelConfig& channel : config.channels) {
      LcSchedState queue{};
      queue.lcid = channel.lcid;
      queue.config = &channel;
      queue.dl_open = true;
      queue.gfbr_dl_tokens = queue.gfbr_ul_tokens = 10'000;
      queue.mfbr_dl_tokens = queue.mfbr_ul_tokens = 20'000;
      state.channels.push_back(queue);
    }
    states_.push_back(state);
    return states_.back();
  }
  std::vector<int> dl_order() {
    StaticVector<UeIndex, kMaxUe> out;
    policy_.rank_dl(states_, slot_point(0), out);
    return list(out);
  }
  std::vector<int> ul_order() {
    StaticVector<UeIndex, kMaxUe> out;
    policy_.rank_ul(states_, slot_point(0), out);
    return list(out);
  }
  static std::vector<int> list(const StaticVector<UeIndex, kMaxUe>& ues) {
    std::vector<int> result;
    for (const UeIndex ue : ues) {
      result.push_back(static_cast<int>(ue));
    }
    return result;
  }

  std::vector<UeL2Config> configs_;
  std::vector<UeSchedState> states_;
  PriorityPolicy policy_;
};

const Flow kSrb1 = test::signalling(1), kSrb2 = test::signalling(2);
const Flow kVoice = test::voice(1, 60, true, true);
const Flow kData = test::best_effort(2, Traffic::Full, Traffic::Full);
const Flow kIms = [] {
  Flow flow = test::best_effort(3, Traffic::None, Traffic::None, 5, 10);
  flow.channel.lcg = 1;
  flow.channel.priority = 4;
  flow.channel.qos.an_pdb_ms = 80;
  return flow;
}();

// The classes of 2.4.1, one UE in each
TEST_F(PolicyTest, ClassesInTheirOrder) {
  states_.reserve(kMaxUe);
  UeSchedState& data = add({kData});
  data.channels[0].pending_bytes = 100'000;
  UeSchedState& voice = add({kVoice});
  voice.channels[0].pending_bytes = 60;
  UeSchedState& late = add({kVoice});
  late.channels[0].pending_bytes = 60;
  late.channels[0].head_wait_us = 41'000;
  UeSchedState& later = add({kVoice});
  later.channels[0].pending_bytes = 60;
  later.channels[0].head_wait_us = 60'000;
  UeSchedState& ims = add({kIms});
  ims.channels[0].pending_bytes = 300;
  UeSchedState& srb2 = add({kSrb2});
  srb2.channels[0].pending_bytes = 10;
  UeSchedState& srb1 = add({kSrb1});
  srb1.channels[0].pending_bytes = 10;
  add({kSrb1});  // nothing to send
  EXPECT_EQ(dl_order(), (std::vector<int>{6, 5, 3, 2, 4, 1, 0}));

  EXPECT_EQ(dl_demand(srb1).first, TrafficClass::Signalling);
  EXPECT_EQ(dl_demand(late).first, TrafficClass::Late);
  EXPECT_EQ(dl_demand(voice).first, TrafficClass::Guaranteed);
  EXPECT_EQ(dl_demand(ims).first, TrafficClass::Guaranteed);
  EXPECT_EQ(dl_demand(data).first, TrafficClass::Shared);
  EXPECT_EQ(dl_demand(data).urgent_bytes, 0U);
  // Half of 80 ms is not more than half.
  late.channels[0].head_wait_us = 40'000;
  EXPECT_EQ(dl_demand(late).first, TrafficClass::Guaranteed);
}

TEST_F(PolicyTest, GuaranteedAndHighestRate) {
  UeSchedState& ue = add({kVoice});
  LcSchedState& queue = ue.channels[0];
  queue.pending_bytes = 50'000;
  // 10000 bytes below GFBR, 10000 more below MFBR
  Demand demand = dl_demand(ue);
  EXPECT_GE(demand.urgent_bytes, 10'000U);
  EXPECT_LE(demand.urgent_bytes, 10'700U);
  EXPECT_GE(demand.bytes, 20'000U);
  EXPECT_LE(demand.bytes, 21'300U);
  queue.gfbr_dl_tokens = -5;
  demand = dl_demand(ue);
  EXPECT_EQ(demand.first, TrafficClass::Shared);
  EXPECT_EQ(demand.shared_priority, 20);
  EXPECT_EQ(demand.urgent_bytes, 0U);
  queue.mfbr_dl_tokens = 0;
  EXPECT_EQ(dl_demand(ue).bytes, 0U);
  EXPECT_TRUE(dl_order().empty());
  queue.head_wait_us = 79'000;  // not even then
  EXPECT_TRUE(dl_order().empty());
}

// UE-AMBR is for non-GBR only (TS 23.501 5.7.2.6).
TEST_F(PolicyTest, AmbrLimitsNonGbrOnly) {
  UeSchedState& ue = add({kSrb1, kVoice, kData});
  ue.ambr_dl_tokens = 500;
  ue.channels[2].pending_bytes = 9'000;
  EXPECT_GE(dl_demand(ue).bytes, 500U);
  EXPECT_LE(dl_demand(ue).bytes, 550U);
  ue.ambr_dl_tokens = -100;
  EXPECT_EQ(dl_demand(ue).bytes, 0U);
  ue.channels[0].pending_bytes = 100;
  ue.channels[1].pending_bytes = 100;
  EXPECT_GE(dl_demand(ue).bytes, 200U);
  EXPECT_EQ(dl_demand(ue).bytes, dl_demand(ue).urgent_bytes);
  ue.channels[1].dl_open = false;  // 9.5
  EXPECT_LT(dl_demand(ue).bytes, 200U);
}

TEST_F(PolicyTest, PriorityLevelBeforeFairness) {
  states_.reserve(4);
  UeSchedState& low = add({kData});
  low.channels[0].pending_bytes = 1000;
  UeSchedState& high = add({test::best_effort(1, Traffic::Full, Traffic::None, 6, 60)});
  high.channels[0].pending_bytes = 1000;
  high.dl_avg_bps = 1e8;
  EXPECT_EQ(dl_order(), (std::vector<int>{1, 0}));
}

TEST_F(PolicyTest, ProportionalFair) {
  states_.reserve(4);
  for (int i = 0; i < 3; ++i) {
    add({kData}).channels[0].pending_bytes = 1000;
  }
  // rate now over average: MCS 0 has 0.2344, MCS 28 5.5547 bits per RE (Table 5.1.3.1-1)
  states_.at(0).dl_mcs = 28;
  states_.at(0).dl_avg_bps = 30e6;  // 0.185 per Mb/s
  states_.at(1).dl_mcs = 0;
  states_.at(1).dl_avg_bps = 1e6;  // 0.234
  states_.at(2).dl_mcs = 28;
  states_.at(2).dl_avg_bps = 50e6;  // 0.111
  EXPECT_EQ(dl_order(), (std::vector<int>{1, 0, 2}));
  states_.at(1).dl_avg_bps = 3e6;  // 0.078
  EXPECT_EQ(dl_order(), (std::vector<int>{0, 2, 1}));
}

// --- UL ------------------------------------------------------------------------------------------

TEST_F(PolicyTest, UlDemand) {
  UeSchedState& ue = add({kSrb1, kVoice, kData});
  EXPECT_EQ(ul_demand(ue).bytes, 0U);
  // 2.4: 128 bytes for a request without a report
  ue.sr_pending = true;
  EXPECT_EQ(ul_demand(ue).bytes, 128U);
  EXPECT_EQ(ul_demand(ue).first, TrafficClass::Signalling);
  ue.sr_pending = false;
  ue.ul_bsr_bytes[4] = 5000;
  ue.ul_bsr_bytes[2] = 60;
  Demand demand = ul_demand(ue);
  EXPECT_EQ(demand.first, TrafficClass::Guaranteed);
  EXPECT_GE(demand.urgent_bytes, 60U);
  EXPECT_LE(demand.urgent_bytes, 80U);
  EXPECT_GE(demand.bytes, 5060U);
  // On the air for the voice packet: what is left can wait.
  ue.ul_granted_bytes = 100;
  demand = ul_demand(ue);
  EXPECT_EQ(demand.first, TrafficClass::Shared);
  EXPECT_EQ(demand.urgent_bytes, 0U);
  EXPECT_GE(demand.bytes, 4960U);
  ue.ul_granted_bytes = 50'000;
  EXPECT_EQ(ul_demand(ue).bytes, 0U);
  EXPECT_TRUE(ul_order().empty());
  // A request although all known data is covered: there is something new.
  ue.sr_pending = true;
  EXPECT_EQ(ul_demand(ue).bytes, 128U);
  // With data that is known: it has waited too long, or there is something of a higher priority
  // (TS 38.321 5.4.5). Class A, but no more than before in haste, or 128 bytes.
  ue.ul_granted_bytes = 0;
  demand = ul_demand(ue);
  EXPECT_EQ(demand.first, TrafficClass::Signalling);
  EXPECT_EQ(demand.urgent_bytes, 128U);
  EXPECT_GE(demand.bytes, 5060U);
  ue.ul_bsr_bytes[2] = 1000;
  demand = ul_demand(ue);
  EXPECT_EQ(demand.first, TrafficClass::Signalling);
  EXPECT_GE(demand.urgent_bytes, 1000U);
  EXPECT_LE(demand.urgent_bytes, 1100U);
  ue.ul_bsr_bytes[2] = 60;
  // More than the report can tell (2.8)
  ue.ul_granted_bytes = 0;
  ue.ul_bsr_bytes[4] = kInf32;
  ue.ambr_ul_tokens = int64_t{1} << 40;
  EXPECT_GT(ul_demand(ue).bytes, 14'081U);  // the largest TB
}

// 2.4.1: a request goes before voice and data, and behind an SRB whose data is known.
TEST_F(PolicyTest, RequestsGoFirst) {
  states_.reserve(5);
  add({kVoice}).ul_bsr_bytes[2] = 60;
  add({kData}).ul_bsr_bytes[4] = 5000;
  UeSchedState& asks = add({kSrb1, kData});
  asks.ul_bsr_bytes[4] = 5000;
  asks.sr_pending = true;
  asks.ul_avg_bps = 1e8;
  add({kSrb1}).ul_bsr_bytes[0] = 50;
  EXPECT_EQ(ul_order(), (std::vector<int>{3, 2, 0, 1}));
}

// 2.4: what a UE could have now is limited by its power and by its share of the slot, with 3 UEs 34
// of the 102 PRBs.
TEST_F(PolicyTest, PowerAndShareLimitTheRateOfTheUplink) {
  states_.reserve(3);
  for (size_t i = 0; i < 3; ++i) {
    add({kData}).ul_bsr_bytes[4] = 5000;
    configs_.at(i).pdcch.coreset_rb_bitmap = 0x1FFFF;
  }
  states_.at(0).ul_avg_bps = 1e6;
  states_.at(0).phr_n_rb = 4;
  states_.at(0).phr_db = 3;  // 8 PRBs
  states_.at(1).ul_avg_bps = 2e6;
  states_.at(1).phr_n_rb = 30;
  states_.at(1).phr_db = 0;
  states_.at(2).ul_avg_bps = 6e6;  // no report yet: the whole share
  // 8, 15 and 5.7 PRBs for each Mb/s. By the MCS alone UE 0 would win.
  EXPECT_EQ(ul_order(), (std::vector<int>{1, 0, 2}));
  // Power for more than the share is no advantage: 8, 4.9 and 5.7.
  states_.at(1).phr_db = 40;
  states_.at(1).ul_avg_bps = 7e6;
  EXPECT_EQ(ul_order(), (std::vector<int>{0, 2, 1}));
}

// 2.4.1: a rate limit gives its bytes in portions of 10 ms, or all that waits: 1250 bytes at 1
// Mb/s.
TEST_F(PolicyTest, RateLimitsGivePortions) {
  UeSchedState& ue = add({kSrb1, kVoice, kData});
  configs_.at(0).sched.ambr_dl = configs_.at(0).sched.ambr_ul = 1'000'000;
  LcSchedState& data = ue.channels[2];
  data.pending_bytes = 5000;
  ue.ambr_dl_tokens = 1249;
  EXPECT_EQ(dl_demand(ue).bytes, 0U);
  ue.ambr_dl_tokens = 1250;
  EXPECT_GE(dl_demand(ue).bytes, 1250U);
  ue.ambr_dl_tokens = 300;
  data.pending_bytes = 300;
  EXPECT_GE(dl_demand(ue).bytes, 300U);
  // A packet of a call does not wait for more than its own tokens.
  LcSchedState& voice = ue.channels[1];
  data.pending_bytes = 0;
  voice.pending_bytes = 40;  // its MFBR of 48 kb/s has portions of 60 bytes
  voice.mfbr_dl_tokens = 40;
  EXPECT_GE(dl_demand(ue).bytes, 40U);
  voice.mfbr_dl_tokens = 39;
  EXPECT_EQ(dl_demand(ue).bytes, 0U);

  // UL: the tokens go when the data come, so a portion on the air is not there for a second grant.
  ue.ul_bsr_bytes[4] = 5000;
  ue.ambr_ul_tokens = 1500;
  EXPECT_GE(ul_demand(ue).bytes, 1500U);
  ue.ul_granted_bytes = 1250;
  EXPECT_EQ(ul_demand(ue).bytes, 0U);
  ue.ambr_ul_tokens = 2600;
  EXPECT_GE(ul_demand(ue).bytes, 1350U);
}

// 6.7: the UE does not have to verify more than integrity_max_kbps_ul.
TEST_F(PolicyTest, IntegrityLimit) {
  Flow flow = kData;
  flow.channel.integrity = true;
  UeSchedState& ue = add({flow});
  ue.ul_bsr_bytes[4] = 5000;
  EXPECT_GE(ul_demand(ue).bytes, 5000U);  // no limit configured
  configs_.at(0).sched.integrity_max_kbps_ul = 64;
  ue.integrity_ul_tokens = 300;
  EXPECT_GE(ul_demand(ue).bytes, 300U);
  EXPECT_LE(ul_demand(ue).bytes, 340U);
}

TEST_F(PolicyTest, SleepingUeIsNotRanked) {
  UeSchedState& ue = add({kData});
  ue.channels[0].pending_bytes = 1000;
  configs_.at(0).sched.drx.enabled = true;
  ue.active_from = slot_point(40);
  ue.active_until = slot_point(60);
  EXPECT_TRUE(dl_order().empty());
}

// --- Token buckets -------------------------------------------------------------------------------

TEST(TokenFiller, GivesTheRateToTheByte) {
  TokenFiller filler;
  int64_t tokens = -7;
  filler.set_rate(12'345, 2000, tokens);
  EXPECT_EQ(tokens, 3086);  // 12345 * 2 s / 8, full at the start
  tokens = 0;
  // 3200 slots are 1.6 s: 12345 * 1.6 / 8 = 2469 bytes
  for (int i = 0; i < 3200; ++i) {
    filler.add_slots(1, tokens);
  }
  EXPECT_EQ(tokens, 2469);
  filler.add_slots(1'000'000, tokens);
  EXPECT_EQ(tokens, 3086);
  // A lower rate cuts what has been saved, a higher one does not add to it.
  filler.set_rate(800, 2000, tokens);
  EXPECT_EQ(tokens, 200);
  filler.set_rate(80'000, 2000, tokens);
  EXPECT_EQ(tokens, 200);
  filler.set_rate(0, 2000, tokens);
  EXPECT_EQ(tokens, 0);
}

TEST_F(PolicyTest, RealTimeRules) {
  for (size_t i = 0; i < kMaxUe; ++i) {
    add({kSrb1, kVoice, kData}).channels[2].pending_bytes = 1000;
  }
  StaticVector<UeIndex, kMaxUe> out;
  const rt::RtScope scope;
  policy_.rank_dl(states_, slot_point(0), out);
  policy_.rank_ul(states_, slot_point(0), out);
}

}  // namespace
}  // namespace gstack::ran
