// All PUSCHs of tests/vectors/uplink (T3), which come from an independent model of the UE: with and
// without UCI, hopping, all ports and constellations, every row of the placeholder table of phy.md
// 3.3. They pass through a channel with a delay, a phase per antenna and little noise; L1 has to
// return the bits that the model sent.

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <random>
#include <span>
#include <string>
#include <vector>

#include "phy/api/messages.h"
#include "phy/common/resource_grid.h"
#include "tests/common/rt_guard/require.h"
#include "tests/phy/channel_estimator/uplink_channel.h"
#include "tests/phy/pusch/pusch_chain.h"
#include "tests/phy/pusch/pusch_transmitter.h"
#include "tests/phy/pusch/pusch_vectors.h"

GSTACK_REQUIRE_RT_GUARD();

namespace gstack::phy {
namespace {

using test::Bits;
using test::payload_bits;
using test::PuschChain;
using test::PuschVector;
using test::Received;

const std::vector<PuschVector>& vectors_of_t3() {
  static const std::vector<PuschVector> all = test::read_pusch_vectors();
  return all;
}

// snr_db: per antenna.
ResourceGrid through_channel(const PuschVector& v, size_t n_rx, double snr_db, uint64_t seed) {
  std::mt19937_64 random(seed);
  std::vector<test::Response> responses;
  for (size_t a = 0; a < n_rx; ++a) {
    responses.emplace_back(test::ChannelSpec{.paths = {}, .delay_ns = 300, .cfo_hz = 50},
                           v.grid.n_subcarriers(), random);
  }
  ResourceGrid received(n_rx, v.cell.carrier_n_rb);
  test::receive(v.grid, responses, std::pow(10, -snr_db / 10), random, received);
  return received;
}

TEST(PuschVectors, TransmitterOfTheTestsMakesThem) {
  for (const PuschVector& v : vectors_of_t3()) {
    SCOPED_TRACE(v.name);
    const test::SentPusch sent = test::transmit(v.cell, v.slot, v.pdu, v.tb, v.uci);
    ASSERT_EQ(sent.ul_sch.size(), v.n_ul_sch_bits);
    for (size_t i = 0; i < sent.ul_sch.size(); ++i) {
      ASSERT_EQ(sent.ul_sch[i], test::bit_at(v.g_ul_sch, i)) << i;
    }
    const size_t width = v.grid.n_subcarriers();
    for (const test::SentElement& e : sent.elements) {
      ASSERT_EQ(static_cast<int>(e.owner), v.owner[e.l * width + e.k]) << int{e.l} << " " << e.k;
    }
    for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
      for (size_t k = 0; k < width; ++k) {
        ASSERT_LT(std::abs(sent.grid.symbol(0, l)[k] - v.grid.symbol(0, l)[k]), 1e-5F)
            << l << " " << k;
      }
    }
  }
}

class PuschVectorsRx : public testing::TestWithParam<size_t> {};
INSTANTIATE_TEST_SUITE_P(Phy, PuschVectorsRx, testing::Values(1, 2));

void expect_part(const UciPart& part, const UciEntry& entry, const Bits& sent, const char* name) {
  ASSERT_EQ(part.n_bits, sent.size()) << name;
  if (sent.empty()) {
    return;
  }
  EXPECT_EQ(part.detection.state, DetState::Present) << name;
  EXPECT_GT(part.detection.margin_db, 0) << name;
  EXPECT_EQ(part.crc, sent.size() >= 12 ? CrcStatus::Ok : CrcStatus::NotPresent) << name;
  EXPECT_EQ(payload_bits(entry, part), sent) << name;
}

TEST_P(PuschVectorsRx, AllBitsArrive) {
  PuschChain chain(GetParam());
  uint64_t seed = 0;
  size_t with_uci = 0;
  for (const PuschVector& v : vectors_of_t3()) {
    SCOPED_TRACE(v.name);
    // A few resource blocks of 256QAM need 30 dB with an estimated channel.
    const Received r =
        chain.receive(v.cell, v.slot, v.pdu, through_channel(v, GetParam(), 35, ++seed));
    ASSERT_TRUE(r.valid);
    EXPECT_EQ(r.crc.handle, v.pdu.handle);
    EXPECT_EQ(r.crc.rnti, v.pdu.rnti);
    EXPECT_EQ(r.crc.harq_id, v.pdu.harq_id);
    ASSERT_EQ(r.crc.pusch.state, DetState::Present);
    EXPECT_GT(r.crc.pusch.margin_db, 5);
    EXPECT_NEAR(static_cast<double>(r.crc.sinr_db), 35, 6);
    EXPECT_NEAR(static_cast<double>(r.crc.rsrp_dbfs), 0, 0.1);
    // Every element of a symbol with DM-RS has the mean energy 1, whatever the antennas are.
    size_t n_rb = 0;
    for (const RbBlock& block : chain.grant().signal.blocks) {
      n_rb += block.n_rb;
    }
    EXPECT_NEAR(static_cast<double>(r.crc.rssi_dbfs),
                10 * std::log10(static_cast<double>(12 * n_rb)), 0.3);
    EXPECT_NEAR(r.crc.timing_offset_ns, 300, 30);

    // The UL-SCH: the sign of every LLR is the bit that was sent, 0 where HARQ-ACK lies.
    const std::span<const int8_t> llr = chain.reception().ul_sch();
    ASSERT_EQ(llr.size(), v.n_ul_sch_bits);
    size_t next = 0;
    size_t wrong = 0;
    for (size_t i = 0; i < v.owner.size(); ++i) {
      if (v.owner_rate_matched[i] != static_cast<uint8_t>(test::Owner::ul_sch)) {
        continue;
      }
      const bool erased = v.owner[i] != v.owner_rate_matched[i];
      for (size_t b = 0; b < v.pdu.qam_order; ++b, ++next) {
        if (erased) {
          ASSERT_EQ(llr[next], 0) << next;
        } else {
          wrong += (llr[next] < 0) != (test::bit_at(v.g_ul_sch, next) != 0) ? 1U : 0U;
        }
      }
    }
    ASSERT_EQ(next, llr.size());
    // At 35 dB, 256QAM has an error in 10^5 bits (half the distance of its points is 4.4 sigma).
    EXPECT_LE(wrong, 5U);

    // Without RV 0 the information may be missing or be parity bits alone. L1 must not make up a TB
    // then: the CRC of zeros is right.
    if (v.pdu.rv == 0) {
      EXPECT_TRUE(r.crc.tb_ok);
      EXPECT_EQ(r.crc.cb_ok_mask, (1U << v.code_blocks) - 1);
    }
    if (r.crc.tb_ok) {
      EXPECT_EQ(r.tb, v.tb);
    }
    EXPECT_EQ(r.crc.n_cb, v.code_blocks);
    EXPECT_FALSE(r.crc.deadline_hit);

    if (has_uci(v.pdu)) {
      ++with_uci;
      EXPECT_EQ(r.uci.handle, v.pdu.handle);
      EXPECT_EQ(r.uci.rnti, v.pdu.rnti);
      EXPECT_EQ(r.uci.source, UciEntry::Source::Pusch);
      expect_part(r.uci.harq, r.uci, v.uci.harq, "HARQ-ACK");
      expect_part(r.uci.csi1, r.uci, v.uci.csi1, "CSI part 1");
      expect_part(r.uci.csi2, r.uci, v.uci.csi2, "CSI part 2");
      EXPECT_EQ(r.uci.sr.n_bits, 0);
    }
    chain.harq().release_all();
  }
  EXPECT_GT(with_uci, 30U);
}

// phy.md 3.3, table of the placeholders. The LLRs of y count only with the sign of the bit before,
// those of x not at all: at -3 dB per element, 1 bit in 2 Q' LLRs is found out of the noise, and
// without the correction half of them would cancel the other half.
TEST_P(PuschVectorsRx, PlaceholdersHelp) {
  PuschChain chain(GetParam());
  size_t rows = 0;
  for (const PuschVector& v : vectors_of_t3()) {
    if (v.uci.harq.empty() || v.uci.harq.size() > 2 || !v.uci.csi1.empty()) {
      continue;
    }
    SCOPED_TRACE(v.name);
    ++rows;
    // y has the sign of c0 wherever it lies: at 20 dB every LLR adds up, so the correlation is 1
    // but for the spread of their sizes.
    const Received r =
        chain.receive(v.cell, v.slot, v.pdu, through_channel(v, GetParam(), 20, rows));
    ASSERT_EQ(r.uci.harq.detection.state, DetState::Present);
    EXPECT_EQ(payload_bits(r.uci, r.uci.harq), v.uci.harq);
    const double n = 2 * v.q_harq;
    // Of a correlation of 1: the threshold is 2.6 / sqrt(n), but never above 0.9.
    const double largest = std::max(10 * std::log10(n / (2.6 * 2.6)), -20 * std::log10(0.9));
    EXPECT_GT(static_cast<double>(r.uci.harq.detection.margin_db), largest - 0.8);
    EXPECT_LT(static_cast<double>(r.uci.harq.detection.margin_db), largest + 0.01);
    chain.harq().release_all();
  }
  EXPECT_EQ(rows, 8U);  // 1 and 2 bits with four constellations
}

}  // namespace
}  // namespace gstack::phy
