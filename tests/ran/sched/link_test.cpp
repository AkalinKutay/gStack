#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <random>

#include "common/rt/guard.h"
#include "ran/mac/sched/link/outer_loop.h"
#include "ran/mac/sched/link/power_control.h"
#include "ran/mac/sched/link/sinr.h"
#include "ran/mac/sched/link/timing_advance.h"
#include "ran/mac/sched/link/ue_link.h"
#include "ran/mac/sched/link/ul_buffer.h"
#include "tests/common/rt_guard/require.h"
#include "tests/ran/grid/test_cell.h"

namespace gstack::ran {
namespace {

GSTACK_REQUIRE_RT_GUARD();

// --- SINR of the MCS -----------------------------------------------------------------------------

// Bits per symbol that a bit-wise receiver gets out of Gray-mapped QAM, by the mutual information
// of every bit of an axis with the received value, integrated over the received value; the labels
// are the reflected Gray code. The generator of the table integrates over the noise and takes the
// labels from the formulas of TS 38.211 5.1.
double bit_capacity(int qam_order, double snr_db) {
  const int bits = qam_order / 2;
  const int levels = 1 << bits;
  double power = 0;
  for (int i = 0; i < levels; ++i) {
    power += std::pow(2 * i - levels + 1, 2) / levels;
  }
  const double sigma = std::sqrt(power) * std::pow(10, -snr_db / 20);
  const double step = sigma / 12;
  double information = 0;
  for (double y = -levels - 8 * sigma; y < levels + 8 * sigma; y += step) {
    double all = 0;
    std::array<double, 4> one{};
    for (int i = 0; i < levels; ++i) {
      const double x = 2 * i - levels + 1;
      const double density = std::exp(-(y - x) * (y - x) / (2 * sigma * sigma)) /
                             (std::sqrt(2 * M_PI) * sigma * levels);
      all += density;
      for (int k = 0; k < bits; ++k) {
        one[static_cast<size_t>(k)] += ((i ^ i >> 1) >> k & 1) != 0 ? density : 0;
      }
    }
    const auto part = [&](double joint) {
      return joint <= 0 ? 0.0 : joint * std::log2(2 * joint / all);
    };
    for (int k = 0; k < bits; ++k) {
      const double set = one[static_cast<size_t>(k)];
      information += step * (part(set) + part(all - set));
    }
  }
  return 2 * information;
}

TEST(Sinr, IsTheCapacityOfTheModulationAndALossOfTheCode) {
  constexpr double kLossDb = 1.2;
  for (const McsTable table : {McsTable::Qam64, McsTable::Qam256}) {
    for (uint8_t mcs = 0; mcs <= max_mcs(table); ++mcs) {
      const ModCod modcod = mcs_modcod(table, mcs);
      const double wanted = modcod.qam_order * modcod.code_rate_x10240 / 10240.0;
      const double sinr = static_cast<double>(mcs_sinr_db(table, mcs)) - kLossDb;
      // The values are rounded to 0.01 dB.
      EXPECT_LT(bit_capacity(modcod.qam_order, sinr - 0.03), wanted) << int{mcs};
      EXPECT_GT(bit_capacity(modcod.qam_order, sinr + 0.03), wanted) << int{mcs};
    }
    for (uint8_t cqi = 1; cqi <= 15; ++cqi) {
      const ModCod modcod = cqi_modcod(table, cqi);
      const double wanted = modcod.qam_order * modcod.code_rate_x10240 / 10240.0;
      const double sinr = static_cast<double>(cqi_sinr_db(table, cqi)) - kLossDb;
      EXPECT_LT(bit_capacity(modcod.qam_order, sinr - 0.03), wanted) << int{cqi};
      EXPECT_GT(bit_capacity(modcod.qam_order, sinr + 0.03), wanted) << int{cqi};
    }
  }
}

// Known limits: never more than Shannon's log2(1 + SNR), which QPSK reaches at a low SNR, and all
// bits at a high one.
TEST(Sinr, ReferenceOfTheTestIsRight) {
  for (const int qam_order : {2, 4, 6, 8}) {
    for (double snr_db = -15; snr_db < 40; snr_db += 5) {
      EXPECT_LT(bit_capacity(qam_order, snr_db), std::log2(1 + std::pow(10, snr_db / 10)));
    }
    EXPECT_NEAR(bit_capacity(qam_order, 45), qam_order, 1e-3);
  }
  EXPECT_GT(bit_capacity(2, -15), 0.98 * std::log2(1 + std::pow(10, -1.5)));
}

// Codes of about 1000 bits with an error rate of 0.01, from tests/phy/modulation/
// demapper_loss_test.cpp; long codes at 0.1 are up to 1.5 dB better.
TEST(Sinr, LiesBelowTheMeasuredShortCodes) {
  struct Point {
    int qam_order;
    double code_rate, snr_db;
  };
  for (const Point& point :
       {Point{2, 1000.0 / 2200, 1.25}, Point{4, 1000.0 / 3012, 4.2}, Point{4, 1000.0 / 1556, 9.35},
        Point{6, 1000.0 / 2340, 9.9}, Point{6, 1056.0 / 1140, 20.45},
        Point{8, 1000.0 / 1504, 19.45}, Point{8, 1056.0 / 1144, 26.15}}) {
    // The two MCS around the code rate, in the table that has the modulation
    const McsTable table = point.qam_order == 8 ? McsTable::Qam256 : McsTable::Qam64;
    double below = -100;
    double above = 100;
    for (uint8_t mcs = 0; mcs <= max_mcs(table); ++mcs) {
      const ModCod modcod = mcs_modcod(table, mcs);
      const double rate = modcod.code_rate_x10240 / 10240.0;
      if (modcod.qam_order == point.qam_order) {
        below =
            rate <= point.code_rate + 0.01 ? static_cast<double>(mcs_sinr_db(table, mcs)) : below;
        above = rate >= point.code_rate - 0.01
                    ? std::min(above, static_cast<double>(mcs_sinr_db(table, mcs)))
                    : above;
      }
    }
    EXPECT_GT(point.snr_db, below - 0.1) << point.qam_order << " " << point.code_rate;
    EXPECT_LT(point.snr_db, above + 1.6) << point.qam_order << " " << point.code_rate;
  }
}

TEST(Sinr, HighestMcs) {
  for (const McsTable table : {McsTable::Qam64, McsTable::Qam256}) {
    EXPECT_EQ(highest_mcs(table, -30), 0);
    EXPECT_EQ(highest_mcs(table, 40), max_mcs(table));
    for (uint8_t mcs = 1; mcs <= max_mcs(table); ++mcs) {
      EXPECT_GE(highest_mcs(table, mcs_sinr_db(table, mcs)), mcs);
      EXPECT_LT(highest_mcs(table, mcs_sinr_db(table, mcs) - 0.01F), mcs);
    }
  }
  // TS 38.213 7.1.1 with K_S = 1.25: 10 log10(2^(1.25 * 0.2344) - 1) = -6.48 for MCS 0
  EXPECT_NEAR(delta_tf_db(McsTable::Qam64, 0), 10 * std::log10(std::exp2(1.25 * 0.234375) - 1),
              0.01);
  EXPECT_NEAR(delta_tf_db(McsTable::Qam256, 27), 10 * std::log10(std::exp2(1.25 * 7.40625) - 1),
              0.01);
}

TEST(Sinr, DciNeedsLessOnMoreCces) {
  EXPECT_GT(dci_sinr_db(45, 2), dci_sinr_db(45, 4) + 3);
  EXPECT_GT(dci_sinr_db(45, 4), dci_sinr_db(45, 8) + 3);
  EXPECT_GT(dci_sinr_db(60, 2), dci_sinr_db(40, 2));
}

// --- Outer loop ----------------------------------------------------------------------------------

// Whatever the error of the SINR is, NACKs settle at the target.
TEST(OuterLoop, SettlesAtTheTarget) {
  for (const double error_db : {-6.0, -2.0, 0.0, 3.0, 8.0}) {
    for (const double true_snr : {1.0, 6.0, 12.0}) {  // the highest MCS needs 14.9 dB
      std::mt19937 engine(7);
      std::uniform_real_distribution<> uniform;
      OuterLoop loop(0.5F, 0.1F);
      loop.set_sinr(static_cast<float>(true_snr + error_db));
      int lost = 0;
      constexpr int kSettling = 2000;
      constexpr int kBlocks = 100'000;
      for (int i = 0; i < kSettling + kBlocks; ++i) {
        const uint8_t mcs = highest_mcs(McsTable::Qam256, loop.sinr_db());
        const double needed = 0.7 * mcs - 4;  // not the values of the table
        const bool nack = uniform(engine) < 1 / (1 + 9 * std::exp(5 * (true_snr - needed)));
        const auto harq_id = static_cast<uint8_t>(i % 16);
        loop.on_sent(harq_id, true);
        loop.on_result(harq_id, nack ? Olla::Nack : Olla::Ack);
        lost += i >= kSettling && nack ? 1 : 0;
      }
      EXPECT_NEAR(static_cast<double>(lost) / kBlocks, 0.1, 0.02) << error_db << " " << true_snr;
    }
  }
}

TEST(OuterLoop, MovesOnlyWithResultsThatSaySomething) {
  OuterLoop loop(0.5F, 0.1F);
  loop.set_sinr(10);
  loop.on_sent(3, true);
  loop.on_result(3, Olla::None);
  EXPECT_FLOAT_EQ(loop.sinr_db(), 10);
  loop.on_result(3, Olla::Ack);
  EXPECT_FLOAT_EQ(loop.sinr_db(), 10 + 0.5F / 9);
  loop.on_result(3, Olla::Nack);
  EXPECT_FLOAT_EQ(loop.sinr_db(), 10 + 0.5F / 9 - 0.5F);
  // An ACK for less than the SINR allows does not raise it, a NACK counts all the same.
  loop.on_sent(4, false);
  const float before = loop.sinr_db();
  loop.on_result(4, Olla::Ack);
  EXPECT_FLOAT_EQ(loop.sinr_db(), before);
  loop.on_result(4, Olla::Nack);
  EXPECT_FLOAT_EQ(loop.sinr_db(), before - 0.5F);
}

TEST(OuterLoop, DoesNotWindUp) {
  OuterLoop loop(0.5F, 0.1F);
  loop.set_range(-9, 26);
  loop.set_sinr(25);
  loop.on_sent(0, true);
  for (int i = 0; i < 10'000; ++i) {
    loop.on_result(0, Olla::Ack);
  }
  EXPECT_NEAR(loop.sinr_db(), 26, 0.01);
  loop.set_sinr(5);
  for (int i = 0; i < 10'000; ++i) {
    loop.on_result(0, Olla::Nack);
  }
  EXPECT_NEAR(loop.sinr_db(), -9, 0.51);
  // Beyond the range already: it stays where it is.
  loop.set_sinr(60);
  const float offset = loop.offset_db();
  loop.on_result(0, Olla::Ack);
  EXPECT_FLOAT_EQ(loop.offset_db(), offset);
}

// --- Power ---------------------------------------------------------------------------------------

TEST(PowerLoop, WaitsUntilACommandShows) {
  PowerLoop loop;
  EXPECT_EQ(loop.command(slot_point(8), 10, -10), kTpcNone);  // nothing heard yet
  loop.on_sinr(slot_point(8), 5);
  EXPECT_EQ(loop.command(slot_point(18), 10, -10), 3);  // + 3 dB
  EXPECT_EQ(loop.command(slot_point(19), 10, -10), kTpcNone);
  loop.on_sinr(slot_point(9), 5);  // from before the command
  EXPECT_FLOAT_EQ(*loop.sinr_db(), 5);
  EXPECT_EQ(loop.pending_db(), 3);
  loop.on_sinr(slot_point(18), 8);
  EXPECT_FLOAT_EQ(*loop.sinr_db(), 8);  // as expected: the filter adds nothing
  EXPECT_EQ(loop.pending_db(), 0);
  EXPECT_EQ(loop.command(slot_point(28), 2, -2), 2);
  loop.on_sinr(slot_point(28), 9);
  EXPECT_EQ(loop.command(slot_point(38), 0.9F, -0.9F), kTpcNone);
  EXPECT_EQ(loop.command(slot_point(38), -2, 2), 0);  // - 1 dB
}

class UeLinkTest : public testing::Test {
 protected:
  UeLinkTest() {
    cell_ = test::make_test_cell({});
    cell_.p0_nominal_pusch_dbm = -96;
    cell_.p0_nominal_pucch_dbm = -100;
    mac_.olla_step_db = 0.5F;
    mac_.olla_target_bler = 0.1F;
    params_ = make_link_params(cell_, mac_);
    config_ = test::make_test_ue(cell_, 0);
  }

  // A PUSCH of 10 PRBs in process 0 with this SINR; returns the TPC command in dB.
  int pusch(UeLink& link, float sinr_db, std::optional<int> ph_db = std::nullopt) {
    slot_ += 10;
    const uint8_t field = link.pusch_tpc(slot_point(slot_), sharing_);
    link.on_ul_sent(0, true, config_.pusch.mcs_table, 0, 10, slot_point(slot_));
    CrcResult result{};
    result.slot = slot_point(slot_);
    result.effect.contact = Contact::Heard;
    phy::CrcEntry crc{};
    crc.pusch.state = phy::DetState::Present;
    crc.sinr_db = sinr_db;
    link.on_pusch(result, crc);
    if (ph_db) {
      link.on_power_headroom(phr(*ph_db), 0);
    }
    return kTpcDb[field];
  }
  static PowerHeadroom phr(int ph_db) {
    return {.ph_db = static_cast<int8_t>(ph_db), .p_cmax_dbm = 23, .power_backoff = false};
  }
  static void report(UeLink& link, uint8_t cqi) {
    UciResult result{};
    result.cqi = cqi;
    link.on_uci(result, {});
  }
  static void answer(UeLink& link, bool missed, int n = 1) {
    UciResult result{};
    result.effect = {.olla = Olla::None,
                     .contact = missed ? Contact::Missed : Contact::Heard,
                     .raise_al = missed};
    for (int i = 0; i < n; ++i) {
      link.on_uci(result, {});
    }
  }

  CellConfig cell_{};
  MacConfig mac_{};
  LinkParams params_{};
  UeL2Config config_{};
  int64_t slot_ = 8;
  float sharing_ = 1;  // UEs with UL data
};

// ran-protocols.md 6.1: P0 of -96 dBm gives 15.4 dB, -100 dBm 11.4 dB.
TEST_F(UeLinkTest, TargetsComeFromP0) {
  EXPECT_NEAR(params_.pusch_p0_sinr_db, 15.4, 0.05);
  EXPECT_NEAR(params_.pucch_p0_sinr_db, 11.4, 0.05);
}

// Runs the loop with a UE whose SINR follows the commands; returns where it ends.
TEST_F(UeLinkTest, PuschPowerFitsTheUe) {
  const auto settle = [&](double open_db, double max_db) {
    UeLink link(params_, config_);
    double sinr = open_db;
    for (int i = 0; i < 200; ++i) {
      const double limit = max_db - 10;  // 10 PRBs
      const auto ph = static_cast<int>(std::floor(limit - sinr));
      const int step = pusch(link, static_cast<float>(std::min(sinr, limit)), ph);
      sinr += step;
    }
    return sinr;
  };
  // 106 PRBs take 20.3 dB. A UE with power to spare gets what the highest MCS needs, 19.7 dB for
  // 64QAM. One that could not fill the carrier with that comes down until it can, also below P0,
  // but not below 0 dB.
  EXPECT_NEAR(settle(15.4, 70), 20.7, 1.5);
  EXPECT_NEAR(settle(5, 70), 20.7, 1.5);
  EXPECT_NEAR(settle(30, 70), 20.7, 1.5);
  EXPECT_NEAR(settle(15.4, 38), 17.7, 1.5);  // 38 - 20.3
  EXPECT_NEAR(settle(15.4, 30), 9.7, 1.5);
  EXPECT_NEAR(settle(20, 30), 9.7, 1.5);
  EXPECT_NEAR(settle(4, 13), 0, 1.5);
  EXPECT_NEAR(settle(-5, 13), 0, 1.5);
  // With others it is its share of the carrier that counts: with 4 UEs 26.5 PRBs, 14.2 dB, with 8
  // 13.25 PRBs, 11.2 dB.
  sharing_ = 4;
  EXPECT_NEAR(settle(15.4, 30), 15.4, 1.5);
  EXPECT_NEAR(settle(15.4, 24), 9.8, 1.5);
  sharing_ = 8;
  EXPECT_NEAR(settle(15.4, 24), 12.8, 1.5);
  EXPECT_NEAR(settle(4, 13), 1.8, 1.5);
  EXPECT_NEAR(settle(15.4, 70), 20.7, 1.5);
}

// 2.9: before the first report nobody knows whether the UE has the power for more than P0.
TEST_F(UeLinkTest, WithoutAReportPowerGoesUpToP0Only) {
  UeLink link(params_, config_);
  EXPECT_EQ(pusch(link, 15.4F), 0);
  EXPECT_EQ(pusch(link, 15.4F), 0);
  UeLink weak(params_, config_);
  pusch(weak, 5);
  EXPECT_EQ(pusch(weak, 5), 3);
}

TEST_F(UeLinkTest, HeadroomLimitsThePrbs) {
  UeLink link(params_, config_);
  EXPECT_EQ(link.max_ul_prbs(McsTable::Qam64, 5), 106);  // no report yet
  pusch(link, 15.4F, 3);
  // 10 PRBs with 3 dB left: 20 PRBs (2.4)
  EXPECT_EQ(link.max_ul_prbs(McsTable::Qam64, 5), 19);
  pusch(link, 15.4F, 0);
  EXPECT_EQ(link.max_ul_prbs(McsTable::Qam64, 5), 10);
  pusch(link, 15.4F, -6);
  EXPECT_EQ(link.max_ul_prbs(McsTable::Qam64, 5), 2);
  pusch(link, 15.4F, -33);
  EXPECT_EQ(link.max_ul_prbs(McsTable::Qam64, 5), 1);
}

// What the report says is true for the PUSCH that it was computed for. Every command since then
// takes from the headroom, whether it was heard already or not.
TEST_F(UeLinkTest, CommandsAfterTheReportTakeHeadroom) {
  UeLink link(params_, config_);
  pusch(link, -5, 5);  // 10 PRBs with 5 dB left: 31 PRBs
  EXPECT_EQ(link.max_ul_prbs(McsTable::Qam64, 5), 31);
  slot_ += 10;
  EXPECT_EQ(kTpcDb[link.pusch_tpc(slot_point(slot_), sharing_)], 3);
  EXPECT_EQ(link.max_ul_prbs(McsTable::Qam64, 5), 15);
  EXPECT_EQ(pusch(link, -2), 0);
  EXPECT_EQ(link.max_ul_prbs(McsTable::Qam64, 5), 15);
}

// The UE has computed the report for the first PUSCH of the TB; the repetition that L1 has decoded
// has other RBs, and commands that the UE did not know then.
TEST_F(UeLinkTest, ReportInARepeatedTb) {
  UeLink link(params_, config_);
  pusch(link, 5);
  slot_ += 10;
  EXPECT_EQ(kTpcDb[link.pusch_tpc(slot_point(slot_), sharing_)], 3);
  link.on_ul_sent(3, true, McsTable::Qam64, 0, 40, slot_point(slot_));
  // L1 hears it, but cannot decode it. So the next command is given, with the repetition.
  CrcResult result{};
  result.harq_id = 3;
  result.slot = slot_point(slot_);
  phy::CrcEntry crc{};
  crc.pusch.state = phy::DetState::Present;
  crc.sinr_db = 8;
  link.on_pusch(result, crc);
  slot_ += 10;
  EXPECT_EQ(kTpcDb[link.pusch_tpc(slot_point(slot_), sharing_)], 3);
  link.on_ul_sent(3, false, McsTable::Qam64, 0, 5, slot_point(slot_));
  result.slot = slot_point(slot_);
  crc.sinr_db = 11;
  link.on_pusch(result, crc);
  // 40 PRBs with 0 dB left are 40 PRBs, less the 3 dB of the second command.
  link.on_power_headroom(phr(0), 3);
  EXPECT_EQ(link.max_ul_prbs(McsTable::Qam64, 5), 20);
}

// A command that lowers the power is certain to come, so the MCS counts on it at once. One that
// raises it does nothing before it is heard: the UE may have no power left.
TEST_F(UeLinkTest, McsCountsOnLessPower) {
  UeLink link(params_, config_);
  const auto mcs = [&] { return link.ul_mcs(McsTable::Qam64, slot_point(slot_ + 10)); };
  // An SINR where 1 dB makes a difference in either direction
  const float sinr_db = mcs_sinr_db(McsTable::Qam64, 12) + 0.1F;
  pusch(link, sinr_db);
  EXPECT_EQ(mcs(), 12);
  EXPECT_EQ(kTpcDb[link.pusch_tpc(slot_point(slot_ + 10), sharing_)], 3);  // to P0
  EXPECT_EQ(mcs(), 12);

  const float high_db = mcs_sinr_db(McsTable::Qam64, 28) + 0.1F;
  UeLink strong(params_, config_);
  pusch(strong, high_db, 0);  // no power left for more PRBs
  ASSERT_EQ(strong.ul_mcs(McsTable::Qam64, slot_point(slot_ + 10)), 28);
  EXPECT_EQ(kTpcDb[strong.pusch_tpc(slot_point(slot_ + 10), sharing_)], -1);
  EXPECT_EQ(strong.ul_mcs(McsTable::Qam64, slot_point(slot_ + 10)),
            highest_mcs(McsTable::Qam64, high_db - 1));
}

// UCI on a PUSCH has the power of the PUSCH and tells nothing of the PUCCH.
TEST_F(UeLinkTest, UciOnAPuschIsNoPucch) {
  UeLink link(params_, config_);
  phy::UciEntry uci{};
  uci.harq.n_bits = 1;
  uci.harq.detection.state = phy::DetState::Present;
  uci.sinr_db = 30;
  uci.source = phy::UciEntry::Source::Pusch;
  link.on_uci({}, uci);
  EXPECT_FALSE(link.pucch_sinr_db());
  EXPECT_EQ(link.pucch_tpc(slot_point(18)), kTpcNone);
  uci.source = phy::UciEntry::Source::PucchF0;
  link.on_uci({}, uci);
  EXPECT_FLOAT_EQ(*link.pucch_sinr_db(), 30);
  EXPECT_EQ(kTpcDb[link.pucch_tpc(slot_point(18))], -1);
}

// --- A UE that is somewhere else now ---

// 2.9, TS 38.331 5.3.7.2: in a re-establishment the UE releases its CSI resources, so nothing would
// lower an MCS that is too high but the NACKs, of which every TB takes four.
TEST_F(UeLinkTest, MacResetForgetsThePlace) {
  UeLink link(params_, config_);
  const uint8_t first_dl = link.dl_mcs(McsTable::Qam64);
  const uint8_t first_ul = link.ul_mcs(McsTable::Qam64, slot_point(18));
  report(link, 15);
  UciResult acks{};
  acks.acks.push_back({.harq_id = 0, .ok = true, .given_up = false, .olla = Olla::Ack});
  link.on_dl_sent(0, McsTable::Qam256, 27);
  link.on_uci(acks, {});
  EXPECT_GT(link.dl_offset_db(), 0);
  pusch(link, 5, 0);
  answer(link, true);
  EXPECT_NE(link.pusch_tpc(slot_point(slot_ + 10), sharing_), kTpcNone);
  phy::UciEntry uci{};
  uci.harq.n_bits = 1;
  uci.harq.detection.state = phy::DetState::Present;
  uci.sinr_db = 3;
  link.on_uci({}, uci);
  EXPECT_NE(link.pucch_tpc(slot_point(slot_ + 10)), kTpcNone);

  link.on_mac_reset();
  EXPECT_EQ(link.dl_mcs(McsTable::Qam64), first_dl);
  EXPECT_FLOAT_EQ(link.dl_offset_db(), 0);
  EXPECT_EQ(link.ul_mcs(McsTable::Qam64, slot_point(slot_ + 10)), first_ul);
  EXPECT_FLOAT_EQ(link.ul_offset_db(), 0);
  EXPECT_FALSE(link.pusch_sinr_db());
  EXPECT_FALSE(link.pucch_sinr_db());
  EXPECT_EQ(link.max_ul_prbs(McsTable::Qam64, 5), 106);
  // No command is on the way any more, so the first PUSCH may be answered with one.
  pusch(link, 5);
  EXPECT_FLOAT_EQ(*link.pusch_sinr_db(), 5);
  EXPECT_EQ(kTpcDb[link.pusch_tpc(slot_point(slot_ + 10), sharing_)], 3);
}

// A UE that is known to be in a bad place is not taken for a better one.
TEST_F(UeLinkTest, ABadPlaceIsNotForgotten) {
  for (const bool by_reset : {false, true}) {
    UeLink link(params_, config_);
    const uint8_t first = link.dl_mcs(McsTable::Qam64);
    report(link, 1);
    const uint8_t bad = link.dl_mcs(McsTable::Qam64);
    ASSERT_LT(bad, first);
    by_reset ? link.on_mac_reset() : link.on_random_access(false);
    EXPECT_EQ(link.dl_mcs(McsTable::Qam64), bad);
  }
}

TEST_F(UeLinkTest, RandomAccessForgetsThePlace) {
  for (const bool has_cqi : {false, true}) {
    UeLink link(params_, config_);
    report(link, 12);
    UciResult nacks{};
    nacks.acks.push_back({.harq_id = 0, .ok = false, .given_up = false, .olla = Olla::Nack});
    link.on_uci(nacks, {});
    const uint8_t before = link.dl_mcs(McsTable::Qam256);
    pusch(link, 5, 3);
    link.on_random_access(has_cqi);
    EXPECT_LT(link.dl_mcs(McsTable::Qam256), before);
    EXPECT_FALSE(link.pusch_sinr_db());
    EXPECT_EQ(link.max_ul_prbs(McsTable::Qam64, 5), 19);  // the UE sends no other report for it
    // The offset is about the CQIs of this UE. It is good for the next one, and for nothing else.
    EXPECT_FLOAT_EQ(link.dl_offset_db(), has_cqi ? -0.5F : 0.0F);
    report(link, 12);
    EXPECT_EQ(link.dl_mcs(McsTable::Qam256) == before, has_cqi);
  }
}

// With deltaMCS the UE adds power for the MCS (TS 38.213 7.1.1), which costs PRBs.
TEST_F(UeLinkTest, DeltaMcsCostsHeadroom) {
  config_.pusch.delta_mcs = true;
  UeLink link(params_, config_);
  pusch(link, 9, 10);  // MCS 0: Delta_TF = -6.5 dB; 10 PRBs with 10 dB left
  EXPECT_NEAR(link.max_ul_prbs(McsTable::Qam64, 0), 100, 1);
  // MCS 16: 9.2 dB, 15.7 dB more
  EXPECT_EQ(link.max_ul_prbs(McsTable::Qam64, 16), 2);
  // 9 dB with -6.5 dB is 15.5 dB with 0 dB; the UE adds 20.9 dB for MCS 28, which needs 19.7 dB.
  EXPECT_EQ(link.ul_mcs(McsTable::Qam64, slot_point(slot_ + 10)), 28);
}

TEST_F(UeLinkTest, SilenceLowersTheMcs) {
  UeLink link(params_, config_);
  pusch(link, 12);
  const uint8_t mcs = link.ul_mcs(McsTable::Qam64, slot_point(slot_ + 400));
  EXPECT_EQ(mcs, highest_mcs(McsTable::Qam64, 12));
  EXPECT_EQ(link.ul_mcs(McsTable::Qam64, slot_point(slot_ + 401)), mcs - 1);
  // 1.5 hours: half of the period of SlotPoint has 10485760 slots
  EXPECT_EQ(link.ul_mcs(McsTable::Qam64, slot_point(slot_ + 10'800'000)), mcs - 1);
}

TEST_F(UeLinkTest, CqiGivesTheMcs) {
  UeLink link(params_, config_);
  UciResult result{};
  phy::UciEntry uci{};
  for (uint8_t cqi = 1; cqi <= 15; ++cqi) {
    result.cqi = cqi;
    link.on_uci(result, uci);
    const ModCod wanted = cqi_modcod(McsTable::Qam256, cqi);
    const ModCod got = mcs_modcod(McsTable::Qam256, link.dl_mcs(McsTable::Qam256));
    // TS 38.214 5.2.2.1: a TB with modulation and code rate of the CQI has an error rate of 0.1.
    // CQI 1 is below the lowest MCS.
    if (link.dl_mcs(McsTable::Qam256) != 0) {
      EXPECT_LE(got.qam_order * got.code_rate_x10240,
                wanted.qam_order * wanted.code_rate_x10240 + 1)
          << int{cqi};
    }
    if (cqi > 1) {
      const ModCod next = mcs_modcod(
          McsTable::Qam256, static_cast<uint8_t>(std::min(27, link.dl_mcs(McsTable::Qam256) + 1)));
      EXPECT_GE(next.qam_order * next.code_rate_x10240, wanted.qam_order * wanted.code_rate_x10240)
          << int{cqi};
    }
  }
  result.cqi = 0;
  link.on_uci(result, uci);
  EXPECT_EQ(link.dl_mcs(McsTable::Qam256), 0);
  EXPECT_EQ(link.aggregation_level(45), 8);
}

// 2.9: a UE that has missed a DCI may have sent the CSI bits elsewhere. Such a CQI counts if it is
// lower than the one in use, or if the next report says the same.
TEST_F(UeLinkTest, CqiInDoubt) {
  UeLink link(params_, config_);
  const auto mcs_after = [&](uint8_t cqi, bool in_doubt) {
    UciResult result{};
    result.cqi = cqi;
    result.cqi_in_doubt = in_doubt;
    link.on_uci(result, {});
    return link.dl_mcs(McsTable::Qam256);
  };
  const uint8_t before = link.dl_mcs(McsTable::Qam256);
  EXPECT_EQ(mcs_after(14, true), before);
  const uint8_t at_7 = mcs_after(7, false);
  EXPECT_EQ(mcs_after(14, true), at_7);
  EXPECT_EQ(mcs_after(12, true), at_7);  // not the same again
  EXPECT_EQ(mcs_after(7, false), at_7);
  EXPECT_EQ(mcs_after(12, true), at_7);  // the last one was certain
  const uint8_t at_12 = mcs_after(12, true);
  EXPECT_GT(at_12, at_7);
  const uint8_t at_4 = mcs_after(4, true);
  EXPECT_LT(at_4, at_7);
  EXPECT_EQ(mcs_after(12, false), at_12);
}

// 2.9: a missed DCI gives one aggregation level more, however many follow, until 40 results in a
// row were heard.
TEST_F(UeLinkTest, MissedDciRaisesTheAggregationLevel) {
  UeLink link(params_, config_);
  report(link, 15);
  EXPECT_EQ(link.aggregation_level(45), 2);
  UciResult nothing{};  // NotProcessed
  link.on_uci(nothing, {});
  EXPECT_EQ(link.aggregation_level(45), 2);
  answer(link, true);
  EXPECT_EQ(link.aggregation_level(45), 4);
  answer(link, true, 5);
  EXPECT_EQ(link.aggregation_level(45), 4);
  answer(link, false, 39);
  EXPECT_EQ(link.aggregation_level(45), 4);
  answer(link, true);  // the count begins again
  answer(link, false, 39);
  EXPECT_EQ(link.aggregation_level(45), 4);
  link.on_uci(nothing, {});
  answer(link, false);
  EXPECT_EQ(link.aggregation_level(45), 2);
}

// A raised level takes at most half of the CORESET: 8 CCEs in 20 MHz, 17 in 40 MHz. What the SINR
// asks for is never cut.
TEST_F(UeLinkTest, RaisedLevelLeavesHalfOfTheCoreset) {
  UeLink link(params_, config_);
  // 45 bits need 1.0, -2.6 and -5.8 dB on 2, 4 and 8 CCEs (dci_sinr_db()).
  const auto levels = [&](uint8_t cqi) {
    report(link, cqi);
    return std::array{link.aggregation_level(45, 8), link.aggregation_level(45, 17)};
  };
  using Levels = std::array<uint8_t, 2>;
  uint8_t cqi_4 = 0;  // that asks for 4 CCEs
  for (uint8_t cqi = 1; cqi <= 15 && cqi_4 == 0; ++cqi) {
    cqi_4 = levels(cqi) == Levels{4, 4} ? cqi : uint8_t{0};
  }
  ASSERT_NE(cqi_4, 0);
  EXPECT_EQ(levels(15), (Levels{2, 2}));
  EXPECT_EQ(levels(0), (Levels{8, 8}));
  answer(link, true);
  EXPECT_EQ(levels(15), (Levels{4, 4}));
  EXPECT_EQ(levels(cqi_4), (Levels{4, 8}));
  EXPECT_EQ(levels(0), (Levels{8, 8}));
  // Without a CQI the level is a guess. A UE that is worse off than that must be reached.
  UeLink fresh(params_, config_);
  EXPECT_EQ(fresh.aggregation_level(45, 8), 4);
  answer(fresh, true);
  EXPECT_EQ(fresh.aggregation_level(45, 8), 8);
}

// --- Timing advance ------------------------------------------------------------------------------

constexpr float kStepNs = 260.4F;  // TS 38.213 4.2 with mu = 1: 512 T_c

TEST(TimingAdvance, CommandsTheOffset) {
  TimingAdvance timing;
  timing.start(slot_point(0), 10240);
  EXPECT_FALSE(timing.due(slot_point(1)));
  int64_t slot = 8;
  // 600 ns late: the filter of 100 ms needs its time for the first step.
  for (; !timing.due(slot_point(slot)); slot += 10) {
    timing.on_offset(slot_point(slot), 600);
    ASSERT_LT(slot, 1000);
  }
  // 1 - 0.95^n > 260 / 600 for n = 12
  EXPECT_NEAR(static_cast<double>(slot), 8 + 10 * 12, 20);
  for (int i = 0; i < 200; ++i, slot += 10) {
    timing.on_offset(slot_point(slot), 600);
  }
  EXPECT_NEAR(timing.offset_ns(), 600, 1);
  EXPECT_EQ(timing.due(slot_point(slot)), 31 + 2);

  timing.on_sent(slot_point(slot), 5);
  EXPECT_FALSE(timing.due(slot_point(slot + 1)));
  timing.on_result(4, true, false, slot_point(slot + 4));   // another process
  timing.on_result(5, false, false, slot_point(slot + 4));  // NACK: HARQ goes on
  EXPECT_FALSE(timing.due(slot_point(slot + 5)));
  timing.on_result(5, true, false, slot_point(slot + 14));
  EXPECT_EQ(timing.offset_ns(), 0);
  // Before the UE has moved
  timing.on_offset(slot_point(slot + 17), 600);
  EXPECT_EQ(timing.offset_ns(), 0);
  timing.on_offset(slot_point(slot + 18), 80);
  EXPECT_GT(timing.offset_ns(), 0);
}

// 2.10: after a random access the UE gets a command whatever the offset is, until one arrives. The
// timer counts from that one.
TEST(TimingAdvance, CommandAfterARandomAccess) {
  TimingAdvance timing;
  timing.start(slot_point(0), 10240);
  timing.on_sent(slot_point(15'000), 3);
  ASSERT_TRUE(timing.expired(slot_point(20'480)));
  timing.on_random_access(slot_point(21'000));
  EXPECT_FALSE(timing.expired(slot_point(21'001)));
  EXPECT_TRUE(timing.is_owed());
  EXPECT_EQ(timing.due(slot_point(21'001)), 31);

  timing.on_sent(slot_point(21'003), 5);
  EXPECT_EQ(timing.carrier(), 5);
  EXPECT_FALSE(timing.due(slot_point(21'004)));
  timing.on_result(3, true, false, slot_point(21'018));  // the TB from before
  EXPECT_TRUE(timing.is_owed());
  EXPECT_FALSE(timing.due(slot_point(21'020)));
  timing.on_result(5, false, true, slot_point(21'058));
  EXPECT_EQ(timing.due(slot_point(21'060)), 31);
  timing.on_sent(slot_point(21'100), 5);
  timing.on_result(5, true, false, slot_point(21'108));
  EXPECT_FALSE(timing.is_owed());
  EXPECT_FALSE(timing.due(slot_point(21'110)));
  EXPECT_FALSE(timing.expired(slot_point(21'100 + 20'479)));
  EXPECT_TRUE(timing.expired(slot_point(21'100 + 20'480)));

  // The timer has not expired: the random access does not stretch it, the command does.
  timing.on_random_access(slot_point(30'000));
  EXPECT_EQ(timing.due(slot_point(30'000)), 31);
  EXPECT_TRUE(timing.expired(slot_point(21'100 + 20'480)));
  timing.on_sent(slot_point(30'001), 2);
  timing.on_result(2, true, false, slot_point(30'008));
  EXPECT_FALSE(timing.expired(slot_point(30'001 + 20'479)));
}

TEST(TimingAdvance, LimitsAndSign) {
  const auto command = [](int32_t offset_ns) {
    TimingAdvance timing;
    timing.start(slot_point(0), kInf16);
    for (int i = 1; i < 100; ++i) {
      timing.on_offset(slot_point(int64_t{100} * i), offset_ns);
    }
    return timing.due(slot_point(10'000));
  };
  EXPECT_FALSE(command(250));
  EXPECT_FALSE(command(-250));
  EXPECT_EQ(command(270), 32);
  EXPECT_EQ(command(-270), 30);
  EXPECT_EQ(command(static_cast<int32_t>(10.4F * kStepNs)), 41);
  EXPECT_EQ(command(100'000), 63);
  EXPECT_EQ(command(-100'000), 0);
}

TEST(TimingAdvance, KeepsTheTimerOfTheUeRunning) {
  TimingAdvance timing;
  timing.start(slot_point(100), 10240);  // 20480 slots
  EXPECT_FALSE(timing.due(slot_point(100 + 10'239)));
  EXPECT_EQ(timing.due(slot_point(100 + 10'240)), 31);  // no change
  EXPECT_FALSE(timing.expired(slot_point(100 + 20'479)));
  EXPECT_TRUE(timing.expired(slot_point(100 + 20'480)));
  timing.on_sent(slot_point(11'000), 1);
  timing.on_result(1, false, true, slot_point(11'020));  // lost: another one is due
  EXPECT_TRUE(timing.due(slot_point(11'021)));
  timing.on_sent(slot_point(12'000), 1);
  timing.on_result(1, true, false, slot_point(12'020));
  EXPECT_FALSE(timing.expired(slot_point(12'000 + 20'479)));
  EXPECT_TRUE(timing.expired(slot_point(12'000 + 20'480)));
  // After release_all() the command is lost as well.
  timing.on_sent(slot_point(12'000 + 10'240), 1);
  timing.on_harq_reset();
  EXPECT_TRUE(timing.due(slot_point(12'000 + 10'241)));
  timing.set_timer(kInf16);
  EXPECT_FALSE(timing.expired(slot_point(5'000'000)));
}

// --- UL buffers ----------------------------------------------------------------------------------

BufferStatus status(uint8_t lcg, uint32_t bytes) {
  BufferStatus result{};
  result.bytes[lcg] = bytes;
  result.known = 0xFF;
  return result;
}

TEST(UlBuffer, ReportsAndGrantsInTheOrderOfTheTbs) {
  UlBuffer buffer;
  buffer.on_grant(0, 1000);
  buffer.on_grant(1, 2000);
  EXPECT_EQ(buffer.granted_bytes(), 3000U);
  // The first TB says what is left after it; the second one is still to take from that.
  buffer.on_done(0);
  EXPECT_TRUE(buffer.on_report(0, status(4, 5000), slot_point(20)));
  buffer.on_sdu(0, 4, 900, slot_point(20));  // in the same TB, not in the report
  EXPECT_EQ(buffer.bytes()[4], 5000U);
  EXPECT_EQ(buffer.granted_bytes(), 2000U);
  buffer.on_done(1);
  buffer.on_sdu(1, 4, 1900, slot_point(21));
  EXPECT_EQ(buffer.bytes()[4], 3100U);
  EXPECT_EQ(buffer.granted_bytes(), 0U);
  buffer.on_sdu(1, 4, 9000, slot_point(21));
  EXPECT_EQ(buffer.bytes()[4], 0U);
}

TEST(UlBuffer, LateTbHasOldNews) {
  UlBuffer buffer;
  buffer.on_grant(0, 1000);  // goes through repetitions
  buffer.on_grant(1, 1000);
  buffer.on_done(1);
  EXPECT_TRUE(buffer.on_report(1, status(4, 700), slot_point(20)));
  EXPECT_EQ(buffer.granted_bytes(), 0U);  // the report was made after the first TB
  buffer.on_done(0);
  EXPECT_FALSE(buffer.on_report(0, status(4, 9000), slot_point(30)));
  buffer.on_sdu(0, 4, 500, slot_point(30));
  EXPECT_EQ(buffer.bytes()[4], 700U);
}

// Msg3 tells more than anything the UE was granted before it.
TEST(UlBuffer, ReportInMsg3) {
  UlBuffer buffer;
  buffer.on_grant(0, 1000);
  buffer.on_grant(1, 1000);
  buffer.on_msg3_report(status(0, 200), slot_point(50));
  EXPECT_EQ(buffer.bytes()[0], 200U);
  EXPECT_EQ(buffer.granted_bytes(), 0U);
  buffer.on_done(1);
  EXPECT_FALSE(buffer.on_report(1, status(0, 999), slot_point(51)));
  buffer.on_grant(1, 1000);
  EXPECT_EQ(buffer.granted_bytes(), 1000U);
  EXPECT_TRUE(buffer.on_report(1, status(0, 100), slot_point(60)));
}

TEST(UlBuffer, UnknownGroupsAndWaiting) {
  UlBuffer buffer;
  buffer.on_grant(0, 100);
  BufferStatus report = status(2, 60);
  buffer.on_report(0, report, slot_point(100));
  report = status(4, 800);
  report.known = 1U << 4;  // a short BSR of a truncated kind
  buffer.on_grant(1, 100);
  buffer.on_report(1, report, slot_point(110));
  EXPECT_EQ(buffer.bytes()[2], 60U);
  EXPECT_EQ(buffer.wait_us(2, slot_point(130)), 15'000U);
  EXPECT_EQ(buffer.wait_us(4, slot_point(130)), 10'000U);
  EXPECT_EQ(buffer.wait_us(0, slot_point(130)), 0U);
  buffer.on_grant(2, 100);
  buffer.on_sdu(2, 4, 100, slot_point(128));
  EXPECT_EQ(buffer.wait_us(4, slot_point(130)), 1'000U);
  buffer.on_report(2, status(4, kInf32), slot_point(130));
  buffer.on_grant(3, 100);
  buffer.on_sdu(3, 4, 100, slot_point(131));
  EXPECT_EQ(buffer.bytes()[4], kInf32);
  buffer.on_grant(4, 100);
  buffer.reset();
  EXPECT_EQ(buffer.granted_bytes(), 0U);
}

TEST(UeLink, RealTimeRules) {
  CellConfig cell = test::make_test_cell({});
  MacConfig mac{};
  mac.olla_step_db = 0.5F;
  mac.olla_target_bler = 0.1F;
  const UeL2Config config = test::make_test_ue(cell, 0);
  const LinkParams params = make_link_params(cell, mac);
  const rt::RtScope scope;
  UeLink link(params, config);
  UciResult uci{};
  uci.cqi = 9;
  link.on_uci(uci, {});
  (void)link.aggregation_level(45);
  (void)link.pusch_tpc(slot_point(8), 1);
  (void)link.max_ul_prbs(McsTable::Qam64, 3);
}

}  // namespace
}  // namespace gstack::ran
