// PUSCH from end to end over fading channels: a short look at the requirements of TS 38.104
// V17.23.0 8.2.1 (all of them are the business of the conformance simulation), and the delays and
// frequency offsets of phy.md 3.6.

#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>

#include "tests/common/tsan_scaled.h"
#include "tests/phy/pusch/pusch_chain.h"
#include "tests/phy/pusch/pusch_link.h"
#include "tests/phy/pusch/pusch_pdus.h"
#include "tests/phy/pusch/reference_channels.h"

namespace gstack::phy {
namespace {

using test::ChannelSpec;
using test::LinkResult;
using test::PuschChain;
using test::ReferenceChannel;
using test::run_link;

class PuschRequirement : public testing::TestWithParam<ReferenceChannel> {};
constexpr const auto channel_name = [](const auto& info) { return std::string(info.param.name); };
INSTANTIATE_TEST_SUITE_P(Phy, PuschRequirement, testing::ValuesIn(test::kReferenceChannels),
                         channel_name);

TEST_P(PuschRequirement, SeventyPercentOfTheThroughput) {
  const ReferenceChannel& c = GetParam();
  const PuschPdu pdu = test::pdu_of(c);
  ASSERT_EQ(8 * pdu.tb_size_bytes, c.tb_bits);
  PuschChain chain(2);
  // Many short stretches: at 10 Hz the channel hardly changes within 100 ms.
  LinkResult sum;
  for (uint64_t seed = 1; seed <= tsan_scaled(15U); ++seed) {
    const LinkResult r =
        run_link(chain, test::cell_of(c), pdu, {.paths = c.paths, .doppler_hz = c.doppler_hz}, 2,
                 c.snr_db, 20, seed);
    sum.slots += r.slots;
    sum.tbs_right += r.tbs_right;
    sum.dtx += r.dtx;
  }
  std::printf("%s at %.1f dB: throughput %.3f, %d of %d taken for DTX\n", c.name, c.snr_db,
              sum.throughput(), sum.dtx, sum.slots);
  EXPECT_GE(sum.throughput(), 0.7);
}

struct Offset {
  const char* name;
  double delay_ns, cfo_hz;
};
class PuschOffset : public testing::TestWithParam<Offset> {};
constexpr const auto offset_name = [](const auto& info) { return std::string(info.param.name); };
// phy.md 3.6: +-380 Hz from the UE at 3.8 GHz. The prefix leaves +-1.2 us for the delay; beyond it
// the symbols disturb each other, which a channel on the grid does not show.
INSTANTIATE_TEST_SUITE_P(Phy, PuschOffset,
                         testing::Values(Offset{"none", 0, 0}, Offset{"late", 1200, 0},
                                         Offset{"early", -1200, 0}, Offset{"high", 0, 380},
                                         Offset{"low", 0, -380}, Offset{"both", 1200, -380}),
                         offset_name);

TEST_P(PuschOffset, NoLossWithinTheLimits) {
  const Offset& o = GetParam();
  PuschChain chain(1);
  // 64QAM: 3 dB above the level where it begins to work.
  const PuschPdu pdu = test::make_pdu({.n_rb = 24, .qam_order = 6, .code_rate_x10240 = 5670});
  const LinkResult r =
      run_link(chain, test::kCell, pdu, {.paths = {}, .delay_ns = o.delay_ns, .cfo_hz = o.cfo_hz},
               1, 14.5, tsan_scaled(100), 7);
  std::printf("%s: BLER %.3f\n", o.name, r.first_bler());
  EXPECT_LE(r.first_wrong, 1);
  EXPECT_NEAR(chain.reception().crc.timing_offset_ns, o.delay_ns, 60);
  EXPECT_NEAR(static_cast<double>(chain.reception().crc.cfo_hz), o.cfo_hz, 40);
}

class NarrowPuschDelay : public testing::TestWithParam<test::NarrowPusch> {};
constexpr const auto narrow_name = [](const auto& info) { return std::string(info.param.name); };
INSTANTIATE_TEST_SUITE_P(Phy, NarrowPuschDelay, testing::ValuesIn(test::kNarrowPuschs),
                         narrow_name);

// The edge of the cell before the timing advance has settled: a few pilots around -4 dB have to do
// for the delay as well.
TEST_P(NarrowPuschDelay, OneMicrosecondCostsLessThanOneDb) {
  const test::NarrowPusch& c = GetParam();
  constexpr double kSnrDb = -4;
  constexpr int kSlots = tsan_scaled(2000);
  const PuschPdu pdu = test::pdu_of(c);
  if (std::string(c.name) == "msg3") {
    ASSERT_EQ(pdu.tb_size_bytes, 7U);
  }
  PuschChain chain(1);
  const auto run = [&](double snr_db, double delay_ns) {
    return test::run_single(chain, test::cell_of(c), pdu, {.paths = {}, .delay_ns = delay_ns}, 1,
                            snr_db, kSlots, 3);
  };
  const test::SingleResult less_snr = run(kSnrDb - 1, 0);
  for (const double delay_ns : {-1000.0, 1000.0}) {
    const test::SingleResult r = run(kSnrDb, delay_ns);
    std::printf("%s, %+.0f ns: BLER %.4f, DTX %.4f; without delay at %.0f dB %.4f\n", c.name,
                delay_ns, r.bler(), r.dtx / static_cast<double>(r.slots), kSnrDb - 1,
                less_snr.bler());
    EXPECT_LE(r.lost, less_snr.lost) << delay_ns;
  }
}

}  // namespace
}  // namespace gstack::phy
