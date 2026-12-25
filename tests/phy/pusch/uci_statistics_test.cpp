// How often data pass for HARQ-ACK, and how often HARQ-ACK is lost (phy.md 3.4, step 7).

#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <random>
#include <vector>

#include "phy/api/messages.h"
#include "phy/common/resource_grid.h"
#include "phy/uplink/pusch_grant.h"
#include "phy/uplink/pusch_receiver.h"
#include "tests/common/tsan_scaled.h"
#include "tests/phy/pusch/pusch_chain.h"
#include "tests/phy/pusch/pusch_noise.h"
#include "tests/phy/pusch/pusch_pdus.h"
#include "tests/phy/pusch/pusch_transmitter.h"

namespace gstack::phy {
namespace {

using test::kCell;
using test::make_pdu;
using test::payload_bits;
using test::UciBits;
using test::with_noise;

// Front end alone, on a grid that is no wider than the PUSCH.
class UciLink {
 public:
  UciLink(uint16_t n_rb, uint64_t seed)
      : cell_{.offset_to_carrier = 5,
              .carrier_n_rb = n_rb,
              .dmrs_type_a_position = 2,
              .ul_harq_processes = 16},
        receiver_(1, n_rb),
        reception_(n_rb),
        random_(seed) {}

  // The UE sends sent, the gNB expects expected.
  const UciEntry& slot(const PuschPdu& sent, const UciBits& uci, const PuschPdu& expected,
                       double snr_db) {
    const test::SentPusch pusch =
        test::transmit(cell_, 8, sent, test::random_tb(random_, sent), uci);
    GSTACK_ASSERT(make_pusch_grant(cell_, 8, expected, grant_));
    receiver_.receive(with_noise(pusch.grid, snr_db, random_), expected, grant_, reception_);
    return reception_.uci;
  }
  const PuschGrant& grant() const { return grant_; }
  const CrcEntry& crc() const { return reception_.crc; }
  std::mt19937_64& random() { return random_; }

 private:
  PuschCell cell_;
  PuschReceiver receiver_;
  PuschReception reception_;
  std::mt19937_64 random_;
  PuschGrant grant_{};
};

// ACKs per bit that L1 reports where the UE has sent data: it has missed the DCI of the PDSCH.
double false_acks(const PuschPdu& sent, uint16_t harq_bits, int n_slots, uint32_t& n_llr) {
  PuschPdu expected = sent;
  expected.uci = {harq_bits, 0, 0, 11, 0, 0, 3};  // beta = 20, as the cell has it
  UciLink link(sent.freq.n_vrb, harq_bits * 10U + sent.qam_order);
  int acks = 0;
  for (int slot = 0; slot < n_slots; ++slot) {
    const UciEntry& entry = link.slot(sent, {}, expected, 25);
    // Otherwise the missing PUSCH would hide the false ACK.
    EXPECT_EQ(link.crc().pusch.state, DetState::Present);
    if (entry.harq.detection.state == DetState::Present) {
      for (const uint8_t bit : payload_bits(entry, entry.harq)) {
        acks += bit;
      }
    } else {
      EXPECT_EQ(entry.harq.detection.state, DetState::Dtx);
      EXPECT_LT(entry.harq.detection.margin_db, 0);
    }
  }
  n_llr = 2U * link.grant().uci.n_harq;
  return acks / static_cast<double>(n_slots * harq_bits);
}

// TS 38.104 V17.23.0 8.3.1 sets no limit for PUSCH; phy.md 3.4 decides 1 % false ACKs per bit.
TEST(PuschUci, DataAreHardlyEverAnAck) {
  constexpr int kSlots = tsan_scaled(6000);
  for (const uint8_t qam_order : {uint8_t{2}, uint8_t{6}}) {
    const uint16_t code_rate = qam_order == 2 ? 4490 : 5670;
    const PuschPdu sent = make_pdu(
        {.n_rb = 6, .qam_order = qam_order, .code_rate_x10240 = code_rate, .carrier_n_rb = 6});
    for (const uint16_t bits :
         {uint16_t{1}, uint16_t{2}, uint16_t{3}, uint16_t{4}, uint16_t{9}, uint16_t{11}}) {
      uint32_t n = 0;
      const double rate = false_acks(sent, bits, kSlots, n);
      std::printf("%d bits, Q_m %d: false ACK %.4f per bit\n", bits, qam_order, rate);
      ASSERT_GE(n, 7U);
      // At the limit, 2 % of the slots have a codeword, half of whose bits are ACKs. The
      // expectation is below that, so two standard deviations of their number are plenty.
      EXPECT_LT(rate, 0.01 + std::sqrt(0.02 / kSlots));
    }
  }
}

// 256QAM with R = 948/1024: HARQ-ACK of one bit gets 3 elements, 6 LLRs, so that 2.6 / sqrt(n) is
// above 1. It has to arrive, and data in its place are an ACK in no more than 2^-6 of all cases.
TEST(PuschUci, OneBitBesideAHighMcs) {
  PuschPdu pdu = make_pdu({.n_rb = 51, .qam_order = 8, .code_rate_x10240 = 9480});
  uint32_t n = 0;
  constexpr int kSlots = tsan_scaled(1500);
  const double rate = false_acks(pdu, 1, kSlots, n);
  ASSERT_EQ(n, 6U);
  std::printf("n = 6: false ACK %.4f\n", rate);
  EXPECT_LT(rate, 1.0 / 64 + 3 * std::sqrt(1.0 / 64 / kSlots));

  pdu.uci = {1, 0, 0, 11, 0, 0, 3};
  UciLink link(51, 5);
  for (int slot = 0; slot < tsan_scaled(300); ++slot) {
    const UciBits uci = test::random_uci(link.random(), pdu.uci);
    const UciEntry& entry = link.slot(pdu, uci, pdu, 25);
    ASSERT_EQ(entry.harq.detection.state, DetState::Present);
    ASSERT_EQ(payload_bits(entry, entry.harq), uci.harq);
  }
}

// phy.md 3.4: with n >= 48 LLRs and n SNR >= 14 dB, at most 2 % of the ACKs are lost.
TEST(PuschUci, AcksAreFoundAtTheirOperatingPoint) {
  for (const uint16_t bits : {uint16_t{1}, uint16_t{2}}) {
    PuschPdu pdu =
        make_pdu({.n_rb = 24, .qam_order = 2, .code_rate_x10240 = 1570, .carrier_n_rb = 24});
    pdu.uci = {bits, 0, 0, 9, 0, 0, 3};
    UciLink link(24, bits);
    const PuschCell cell = {.offset_to_carrier = 5,
                            .carrier_n_rb = 24,
                            .dmrs_type_a_position = 2,
                            .ul_harq_processes = 16};
    PuschGrant grant;
    ASSERT_TRUE(make_pusch_grant(cell, 8, pdu, grant));
    const double n = 2.0 * grant.uci.n_harq;
    ASSERT_GE(n, 48);
    const double snr_db = 14 - 10 * std::log10(n);
    int lost = 0;
    constexpr int kSlots = tsan_scaled(4000);
    for (int slot = 0; slot < kSlots; ++slot) {
      const UciBits uci = test::random_uci(link.random(), pdu.uci);
      const UciEntry& entry = link.slot(pdu, uci, pdu, snr_db);
      const bool found = entry.harq.detection.state == DetState::Present;
      lost += found && payload_bits(entry, entry.harq) == uci.harq ? 0 : 1;
    }
    std::printf("%d bits, n = %.0f at %.1f dB: %.4f lost\n", bits, n, snr_db,
                lost / double{kSlots});
    EXPECT_LE(lost, 0.02 * kSlots + 3 * std::sqrt(0.02 * kSlots));
  }
}

}  // namespace
}  // namespace gstack::phy
