// UCI on PUSCH that comes without what the gNB expects, and before the decoder has done anything
// (phy.md 3.4, step 7; 5.4). uci_statistics_test.cpp counts the errors of the decisions.

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <random>
#include <vector>

#include "common/rt/guard.h"
#include "phy/api/messages.h"
#include "phy/common/resource_grid.h"
#include "phy/uplink/pusch_grant.h"
#include "phy/uplink/pusch_receiver.h"
#include "phy/uplink/pusch_uci.h"
#include "tests/phy/pusch/pusch_chain.h"
#include "tests/phy/pusch/pusch_noise.h"
#include "tests/phy/pusch/pusch_pdus.h"
#include "tests/phy/pusch/pusch_transmitter.h"

namespace gstack::phy {
namespace {

using test::kCell;
using test::make_pdu;
using test::payload_bits;
using test::PuschChain;
using test::Received;
using test::UciBits;
using test::with_noise;

// 12 bits and more have a CRC: a payload that is not there is Fail, not Dtx.
TEST(PuschUci, LongPartsHaveACrc) {
  PuschChain chain(1);
  std::mt19937_64 random(5);
  const PuschPdu sent_pdu = make_pdu({.n_rb = 20});
  PuschPdu expected = sent_pdu;
  expected.uci = {20, 0, 0, 9, 0, 0, 3};
  int fail = 0;
  for (int slot = 0; slot < 50; ++slot) {
    const test::SentPusch sent =
        test::transmit(kCell, 8, sent_pdu, test::random_tb(random, sent_pdu), {});
    const Received r = chain.receive(kCell, 8, expected, with_noise(sent.grid, 20, random));
    EXPECT_EQ(r.uci.harq.detection.state, DetState::Present);
    fail += r.uci.harq.crc == CrcStatus::Fail ? 1 : 0;
    chain.harq().release_all();
  }
  EXPECT_GE(fail, 48);  // the CRC11 passes in 0.4 % of all cases (phy.md 3.4)
}

// phy.md 5.4: the UCI is out before any code block is decoded: here is neither a soft buffer nor a
// decoder.
TEST(PuschUci, NeedsNoDecoder) {
  std::mt19937_64 random(8);
  PuschPdu pdu = make_pdu({.n_rb = 20, .qam_order = 6, .code_rate_x10240 = 7720});
  pdu.uci = {2, 4, 20, 9, 6, 6, 3};
  const UciBits uci = test::random_uci(random, pdu.uci);
  const test::SentPusch sent = test::transmit(kCell, 8, pdu, test::random_tb(random, pdu), uci);
  PuschGrant grant;
  ASSERT_TRUE(make_pusch_grant(kCell, 8, pdu, grant));
  PuschReceiver receiver(1, 51);
  PuschReception reception(51);
  receiver.receive(with_noise(sent.grid, 20, random), pdu, grant, reception);
  EXPECT_EQ(payload_bits(reception.uci, reception.uci.harq), uci.harq);
  EXPECT_EQ(payload_bits(reception.uci, reception.uci.csi1), uci.csi1);
  EXPECT_EQ(payload_bits(reception.uci, reception.uci.csi2), uci.csi2);
  EXPECT_EQ(reception.uci.csi2.crc, CrcStatus::Ok);
  EXPECT_FALSE(reception.crc.tb_ok);
}

// phy.md 6.3: the margin of a part is that of the weaker one of its two criteria, the DM-RS and its
// own LLRs. These agree on zeros: the correlation is 1, its level 2.6 / sqrt(n).
TEST(PuschUci, MarginIsThatOfTheWeakerCriterion) {
  PuschPdu pdu = make_pdu({.n_rb = 20, .qam_order = 2});
  pdu.uci = {2, 4, 0, 9, 6, 0, 3};
  PuschGrant grant;
  ASSERT_TRUE(make_pusch_grant(kCell, 8, pdu, grant));
  const size_t n_llr = size_t{2} * grant.n_re_total;
  const std::vector<uint8_t> sequence(n_llr / 8 + 1);
  detail::PuschUciReceiver receiver(51);
  const double own = 10 * std::log10(2.0 * grant.uci.n_harq / (2.6 * 2.6));
  for (const float dmrs : {0.5F, 60.0F}) {
    std::vector<int8_t> llr(n_llr, 20);
    UciEntry entry = uci_not_processed(pdu);
    {
      const rt::RtScope scope;
      receiver.receive(grant, llr, sequence.data(), dmrs, entry);
    }
    ASSERT_EQ(entry.harq.detection.state, DetState::Present);
    ASSERT_EQ(entry.csi1.detection.state, DetState::Present);
    EXPECT_NEAR(static_cast<double>(entry.harq.detection.margin_db),
                std::min(static_cast<double>(dmrs), own), 0.01);
    EXPECT_LE(entry.csi1.detection.margin_db, dmrs);
    EXPECT_GE(entry.csi1.detection.margin_db, 0.5F);
  }
}

// Without a PUSCH, all parts are Dtx and no bit of the payload is set.
TEST(PuschUci, NothingSent) {
  PuschChain chain(1);
  std::mt19937_64 random(6);
  PuschPdu pdu = make_pdu({.n_rb = 20});
  pdu.uci = {2, 4, 20, 9, 6, 6, 3};
  ResourceGrid silence(1, 51);
  int dtx = 0;
  for (int slot = 0; slot < 200; ++slot) {
    const Received r = chain.receive(kCell, 8, pdu, with_noise(silence, 0, random));
    if (r.crc.pusch.state != DetState::Dtx) {
      chain.harq().release_all();
      continue;
    }
    ++dtx;
    EXPECT_LT(r.crc.pusch.margin_db, 0);
    for (const UciPart* const part : {&r.uci.harq, &r.uci.csi1, &r.uci.csi2}) {
      EXPECT_EQ(part->detection.state, DetState::Dtx);
      EXPECT_EQ(part->detection.margin_db, r.crc.pusch.margin_db);
    }
    EXPECT_EQ(r.uci.csi1.crc, CrcStatus::NotPresent);
    EXPECT_EQ(r.uci.csi2.crc, CrcStatus::Fail);
    for (const uint8_t byte : r.uci.payload) {
      ASSERT_EQ(byte, 0);
    }
  }
  EXPECT_GT(dtx, 180);
}

}  // namespace
}  // namespace gstack::phy
