// The decision whether the UE has sent the PUSCH at all (phy.md 3.3): how often noise passes for
// one, how often a PUSCH does not, and that a PUSCH that was not sent leaves its HARQ record alone.

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <random>
#include <string>
#include <vector>

#include "phy/api/messages.h"
#include "phy/common/resource_grid.h"
#include "phy/uplink/pusch_grant.h"
#include "phy/uplink/pusch_receiver.h"
#include "tests/common/tsan_scaled.h"
#include "tests/phy/channel_estimator/uplink_channel.h"
#include "tests/phy/pusch/pusch_chain.h"
#include "tests/phy/pusch/pusch_noise.h"
#include "tests/phy/pusch/pusch_pdus.h"
#include "tests/phy/pusch/pusch_transmitter.h"

namespace gstack::phy {
namespace {

using test::kCell40;
using test::make_pdu;
using test::mask;
using test::PuschChain;
using test::Received;

constexpr uint16_t kPos1 = mask({2, 11}), kPos2 = mask({2, 7, 11}), kHopping = mask({2, 6, 7, 11});

struct Shape {
  const char* name;
  uint16_t n_rb;
  uint16_t dmrs;
  bool hopping;
  size_t n_rx;
};

PuschPdu pdu_of(const Shape& s) {
  PuschPdu pdu = make_pdu({.n_rb = s.n_rb,
                           .qam_order = 2,
                           .code_rate_x10240 = 1200,  // MCS 0
                           .dmrs_symbol_mask = s.dmrs,
                           .carrier_n_rb = 106});
  pdu.freq_hopping = s.hopping;
  pdu.second_hop_prb = s.hopping ? uint16_t{50} : uint16_t{0};
  return pdu;
}

class PuschDtxShape : public testing::TestWithParam<Shape> {};
// Named here: a parameter "info" inside the macro would shadow the one of GoogleTest.
constexpr const auto shape_name = [](const auto& info) { return std::string(info.param.name); };
INSTANTIATE_TEST_SUITE_P(Phy, PuschDtxShape,
                         testing::Values(Shape{"rb1_pos1", 1, kPos1, false, 1},
                                         Shape{"rb2_pos2", 2, kPos2, false, 1},
                                         Shape{"rb3_hopping", 3, kHopping, true, 1},
                                         Shape{"rb4_pos1", 4, kPos1, false, 1},
                                         Shape{"rb4_pos1_2rx", 4, kPos1, false, 2},
                                         Shape{"rb5_pos1", 5, kPos1, false, 1},
                                         Shape{"rb12_pos1", 12, kPos1, false, 1},
                                         Shape{"rb51_pos1", 51, kPos1, false, 1},
                                         Shape{"rb106_pos1_2rx", 106, kPos1, false, 2}),
                         shape_name);

TEST_P(PuschDtxShape, NoiseIsHardlyEverAPusch) {
  const Shape& s = GetParam();
  PuschPdu pdu = pdu_of(s);
  // A grid that is no wider than the PUSCH: its noise takes most of the time.
  const auto width = static_cast<uint16_t>(s.hopping ? 2 * s.n_rb : s.n_rb);
  pdu.bwp_size = width;
  pdu.second_hop_prb = s.hopping ? s.n_rb : uint16_t{0};
  PuschGrant grant;
  ASSERT_TRUE(make_pusch_grant({.offset_to_carrier = 5,
                                .carrier_n_rb = width,
                                .dmrs_type_a_position = 2,
                                .ul_harq_processes = 16},
                               8, pdu, grant));
  PuschReceiver receiver(s.n_rx, width);
  PuschReception reception(width);
  std::mt19937_64 random(11);
  // The level does not matter.
  std::normal_distribution<float> noise(0, 1e-3F);
  ResourceGrid grid(s.n_rx, width);
  const int n_slots = tsan_scaled(s.n_rb > 20 ? 4'000 : 20'000);
  int present = 0;
  for (int slot = 0; slot < n_slots; ++slot) {
    for (size_t a = 0; a < s.n_rx; ++a) {
      for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
        if ((s.dmrs >> l & 1) != 0) {
          for (cf32& value : grid.symbol(a, l)) {
            value = {noise(random), noise(random)};
          }
        }
      }
    }
    receiver.receive(grid, pdu, grant, reception);
    present += reception.crc.pusch.state == DetState::Present ? 1 : 0;
  }
  const double rate = present / static_cast<double>(n_slots);
  std::printf("%s: noise passes in %.2f %%\n", s.name, 100 * rate);
  // The limit is 1 %; three standard deviations of the count.
  EXPECT_LE(rate, 0.01 + 3 * std::sqrt(0.01 / n_slots));
}

struct Miss {
  size_t pusch;  // in kNarrowPuschs
  double snr_db, limit;
};
class PuschDtxMiss : public testing::TestWithParam<Miss> {};
constexpr const auto miss_name = [](const auto& info) {
  return std::string(test::kNarrowPuschs.at(info.param.pusch).name);
};
// At the SNR where the decoder loses about one PUSCH in ten. The BLER falls by a factor of 7 to 10
// per dB, so that 2 % more lost PUSCHs are less than 0.1 dB. Most of those that are missed could
// not be decoded either: the estimator has taken noise for their delay.
//
// One resource block is different. 12 pilots have to tell the signal, the noise, the delay and the
// frequency offset, and with 1 % false alarms energy detection misses 5.9 % at -1 dB (noncentral F
// distribution). The estimator loses some more.
INSTANTIATE_TEST_SUITE_P(Phy, PuschDtxMiss,
                         testing::Values(Miss{0, -1, 0.12}, Miss{1, -3.5, 0.02},
                                         Miss{2, -4.5, 0.02}, Miss{3, -4.5, 0.02},
                                         Miss{4, -4, 0.02}),
                         miss_name);

TEST_P(PuschDtxMiss, APuschIsFound) {
  const test::NarrowPusch& c = test::kNarrowPuschs.at(GetParam().pusch);
  const PuschCell cell = test::cell_of(c);
  const PuschPdu pdu = test::pdu_of(c);
  PuschGrant grant;
  ASSERT_TRUE(make_pusch_grant(cell, 8, pdu, grant));
  PuschReceiver receiver(1, c.n_rb);
  PuschReception reception(c.n_rb);
  std::mt19937_64 random(17);
  constexpr int kSlots = tsan_scaled(6'000);
  int missed = 0;
  for (int slot = 0; slot < kSlots; ++slot) {
    const test::SentPusch sent = test::transmit(cell, 8, pdu, test::random_tb(random, pdu), {});
    receiver.receive(test::with_noise(sent.grid, GetParam().snr_db, random), pdu, grant, reception);
    missed += reception.crc.pusch.state == DetState::Present ? 0 : 1;
  }
  const double rate = missed / static_cast<double>(kSlots);
  std::printf("%s at %.1f dB: missed %.2f %%\n", c.name, GetParam().snr_db, 100 * rate);
  EXPECT_LE(rate, GetParam().limit);
}

// A grid without a single sample is no PUSCH either.
TEST(PuschDtx, SilenceIsDtx) {
  PuschChain chain(1);
  const Received r =
      chain.receive(kCell40, 8, pdu_of({"", 10, kPos1, false, 1}), ResourceGrid(1, test::kMaxRb));
  EXPECT_EQ(r.crc.pusch.state, DetState::Dtx);
  EXPECT_LT(r.crc.pusch.margin_db, 0);
  EXPECT_TRUE(std::isfinite(r.crc.sinr_db) && std::isfinite(r.crc.rsrp_dbfs) &&
              std::isfinite(r.crc.rssi_dbfs) && std::isfinite(r.crc.pusch.margin_db));
}

// phy.md 3.3 and 6.1: the LLRs of noise do not reach the soft buffer.
TEST(PuschDtx, KeepsTheHarqRecord) {
  PuschChain chain(1);
  PuschPdu pdu = pdu_of({"", 10, kPos1, false, 1});
  PuschGrant grant;
  ASSERT_TRUE(make_pusch_grant(kCell40, 8, pdu, grant));
  HarqRecord* const record = chain.harq().record_for(pdu, grant);
  combine(grant, std::vector<int8_t>(grant.g_bits, 5), *record);
  const std::vector<int8_t> before(record->llr(0), record->llr(0) + grant.segmentation.n_cb);
  const uint64_t rows = record->active_rows;

  pdu.new_data = false;
  pdu.rv = 2;
  const ResourceGrid silence(1, test::kMaxRb);
  const Received r = chain.receive(kCell40, 8, pdu, silence);
  EXPECT_EQ(r.crc.pusch.state, DetState::Dtx);
  EXPECT_FALSE(r.crc.tb_ok);
  EXPECT_EQ(chain.harq().find(pdu.rnti, pdu.harq_id), record);
  EXPECT_EQ(record->active_rows, rows);
  EXPECT_TRUE(std::equal(before.begin(), before.end(), record->llr(0)));
  // A new TB that was not received ends the old one all the same.
  pdu.new_data = true;
  pdu.rv = 0;
  EXPECT_EQ(chain.receive(kCell40, 8, pdu, silence).crc.pusch.state, DetState::Dtx);
  EXPECT_EQ(chain.harq().size(), 0U);
}

}  // namespace
}  // namespace gstack::phy
