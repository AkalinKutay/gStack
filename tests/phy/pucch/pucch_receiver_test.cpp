// What PucchReceiver promises to its caller: which requests it accepts, what an entry holds, and
// that the UEs of a slot do not disturb each other.

#include "phy/uplink/pucch_receiver.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <random>
#include <span>
#include <string>
#include <vector>

#include "phy/uplink/pucch_channel.h"
#include "phy/uplink/pucch_layout.h"
#include "tests/common/rt_guard/require.h"
#include "tests/phy/pucch/pucch_simulation.h"

GSTACK_REQUIRE_RT_GUARD();

namespace gstack::phy {
namespace {

using test::Scenario;
using test::Tally;
using test::Uci;
using test::User;

constexpr size_t kRb = 51;

ResourceGrid noisy_grid(size_t n_rx, double noise_var, std::mt19937_64& random) {
  ResourceGrid grid(n_rx, kRb);
  for (size_t a = 0; a < n_rx; ++a) {
    for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
      for (cf32& value : grid.symbol(a, l)) {
        value = cf32(test::complex_normal(random, noise_var));
      }
    }
  }
  return grid;
}

void send(const User& user, const Uci& uci, std::mt19937_64& random, ResourceGrid& grid) {
  const std::vector<test::SymbolElements> sent = test::transmit(user.pdu, 8, uci);
  for (size_t a = 0; a < grid.n_antennas(); ++a) {
    test::add_received(sent, test::kFlat, 0, user, 0, a, random, grid);
  }
}

std::vector<UciEntry> receive_all(const ResourceGrid& grid, std::span<const PucchPdu> pdus) {
  std::vector<UciEntry> entries(pdus.size());
  PucchReceiver& receiver = test::shared_receiver();
  const rt::RtScope scope;
  receiver.start(grid, 0, {0, 0, 8}, pdus);
  for (size_t i = 0; i < pdus.size(); ++i) {
    entries[i] = receiver.receive(i);
  }
  return entries;
}

bool same(const UciEntry& a, const UciEntry& b) {
  const auto same_part = [](const UciPart& x, const UciPart& y) {
    return x.bit_offset == y.bit_offset && x.n_bits == y.n_bits && x.crc == y.crc &&
           x.detection.state == y.detection.state && x.detection.margin_db == y.detection.margin_db;
  };
  return a.handle == b.handle && a.rnti == b.rnti && a.source == b.source &&
         same_part(a.harq, b.harq) && same_part(a.sr, b.sr) && same_part(a.csi1, b.csi1) &&
         same_part(a.csi2, b.csi2) && a.payload == b.payload && a.sinr_db == b.sinr_db &&
         a.rssi_dbfs == b.rssi_dbfs && a.timing_offset_ns == b.timing_offset_ns;
}

// --- Validity ------------------------------------------------------------------------------------

struct Change {
  const char* what;
  std::function<void(PucchPdu&)> apply;
  bool valid;
};

void expect_validity(const PucchPdu& base, const std::vector<Change>& changes) {
  ASSERT_TRUE(is_valid(base, 0, kRb));
  for (const Change& change : changes) {
    PucchPdu pdu = base;
    change.apply(pdu);
    EXPECT_EQ(is_valid(pdu, 0, kRb), change.valid) << change.what;
  }
}

TEST(PucchValidity, PlaceInSlotAndCarrier) {
  for (const PucchPdu& base :
       {test::format0_pdu(2, 1), test::format1_pdu(1), test::format2_pdu(2, 2, 4)}) {
    const auto last_prb = static_cast<uint16_t>(kRb - base.n_rb);
    expect_validity(
        base, {{"last RB", [&](PucchPdu& p) { p.start_prb = last_prb; }, true},
               {"beyond the BWP", [&](PucchPdu& p) { p.start_prb = last_prb + 1; }, false},
               {"second hop beyond", [&](PucchPdu& p) { p.second_hop_prb = last_prb + 1; }, false},
               {"no second hop",
                [&](PucchPdu& p) {
                  p.freq_hopping = false;
                  p.second_hop_prb = last_prb + 1;
                },
                true},
               {"BWP beyond the carrier", [](PucchPdu& p) { p.bwp_start_crb = 1; }, false},
               {"smaller BWP",
                [](PucchPdu& p) {
                  p.bwp_start_crb = 11;
                  p.bwp_size = 40;
                  p.second_hop_prb = 0;
                },
                true},
               {"beyond the slot", [](PucchPdu& p) { p.start_symbol = 13; }, false},
               {"no symbols", [](PucchPdu& p) { p.n_symbols = 0; }, false},
               {"format 3", [](PucchPdu& p) { p.format = 3; }, false},
               {"no RB", [](PucchPdu& p) { p.n_rb = 0; }, false}});
    PucchPdu below = base;
    below.bwp_start_crb = 4;
    EXPECT_FALSE(is_valid(below, 5, kRb));
    EXPECT_TRUE(is_valid(below, 4, kRb));
  }
}

TEST(PucchValidity, Formats0And1) {
  const std::vector<Change> common = {
      {"2 RB", [](PucchPdu& p) { p.n_rb = 2; }, false},
      {"group hopping 2", [](PucchPdu& p) { p.group_hopping = kGroupHoppingDisable; }, true},
      {"group hopping 3", [](PucchPdu& p) { p.group_hopping = 3; }, false},
      {"hopping identity", [](PucchPdu& p) { p.hopping_id = 1023; }, true},
      {"hopping identity", [](PucchPdu& p) { p.hopping_id = 1024; }, false},
      {"shift 11", [](PucchPdu& p) { p.initial_cyclic_shift = 11; }, true},
      {"shift 12", [](PucchPdu& p) { p.initial_cyclic_shift = 12; }, false},
      {"3 bits", [](PucchPdu& p) { p.harq_bits = 3; }, false},
      {"no bits", [](PucchPdu& p) { p.harq_bits = 0; }, false},
      {"CSI", [](PucchPdu& p) { p.csi1_bits = 1; }, false},
      {"CSI part 2", [](PucchPdu& p) { p.csi2_bits = 1; }, false},
      {"SR alone",
       [](PucchPdu& p) {
         p.harq_bits = 0;
         p.sr_bits = 1;
       },
       true}};
  expect_validity(test::format0_pdu(2, 2), common);
  expect_validity(test::format1_pdu(2), common);
  expect_validity(test::format0_pdu(2, 2),
                  {{"SR and HARQ-ACK", [](PucchPdu& p) { p.sr_bits = 1; }, true},
                   {"2 SR", [](PucchPdu& p) { p.sr_bits = 2; }, false},
                   {"1 symbol", [](PucchPdu& p) { p.n_symbols = 1; }, true},
                   {"3 symbols",
                    [](PucchPdu& p) {
                      p.start_symbol = 0;
                      p.n_symbols = 3;
                    },
                    false}});
  expect_validity(test::format1_pdu(2),
                  {{"SR and HARQ-ACK", [](PucchPdu& p) { p.sr_bits = 1; }, false},
                   {"4 symbols", [](PucchPdu& p) { p.n_symbols = 4; }, true},
                   {"3 symbols", [](PucchPdu& p) { p.n_symbols = 3; }, false}});
  // TS 38.211 V17.11.0 Tables 6.3.2.4.1-1 and 6.4.1.3.1.1-1: the smallest spreading factor.
  constexpr size_t kHopping[] = {1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3};
  constexpr size_t kWithout[] = {2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7};
  for (uint8_t n = 4; n <= 14; ++n) {
    for (const bool hopping : {false, true}) {
      PucchPdu pdu = test::format1_pdu(2, n, hopping);
      const size_t sequences = hopping ? kHopping[n - 4] : kWithout[n - 4];
      pdu.occ_index = static_cast<uint8_t>(sequences - 1);
      EXPECT_TRUE(is_valid(pdu, 0, kRb)) << int{n};
      pdu.occ_index = static_cast<uint8_t>(sequences);
      EXPECT_FALSE(is_valid(pdu, 0, kRb)) << int{n};
    }
  }
}

TEST(PucchValidity, Format2) {
  const auto bits = [](uint16_t harq, uint8_t sr, uint16_t csi) {
    return [=](PucchPdu& p) {
      p.harq_bits = harq;
      p.sr_bits = sr;
      p.csi1_bits = csi;
    };
  };
  expect_validity(test::format2_pdu(1, 1, 4),
                  {{"2 bits", bits(1, 1, 0), false},
                   {"3 bits", bits(1, 1, 1), true},
                   {"11 bits", bits(11, 0, 0), true},
                   {"12 bits and 6 CRC bits in 16", bits(12, 0, 0), false},
                   {"CSI part 2", [](PucchPdu& p) { p.csi2_bits = 4; }, false},
                   {"scrambling identity", [](PucchPdu& p) { p.data_scrambling_id = 1024; }, false},
                   {"DM-RS identity", [](PucchPdu& p) { p.dmrs_scrambling_id = 65535; }, true},
                   {"3 symbols",
                    [](PucchPdu& p) {
                      p.start_symbol = 0;
                      p.n_symbols = 3;
                    },
                    false}});
  // TS 38.212 V17.13.0 6.3.1.2.1, 5.3.1: K + n_PC = A + 6 + 3 up to 19 bits, then A + 11.
  expect_validity(test::format2_pdu(1, 2, 4), {{"19 bits", bits(19, 0, 0), true},
                                               {"21 bits", bits(20, 1, 0), true},
                                               {"22 bits", bits(20, 1, 1), false}});
  expect_validity(test::format2_pdu(16, 2, 4),
                  {{"256 bits", bits(100, 1, 155), true},
                   {"257 bits", bits(100, 1, 156), false},
                   {"17 RB", [](PucchPdu& p) { p.n_rb = 17; }, false}});
}

// --- Entries -------------------------------------------------------------------------------------

TEST(PucchReceiver, NotProcessedNamesAllParts) {
  PucchPdu pdu = test::format2_pdu(2, 2, 4, 5);
  pdu.handle = 9;
  pdu.sr_bits = 2;
  const UciEntry entry = not_processed(pdu);
  EXPECT_EQ(entry.handle, 9U);
  EXPECT_EQ(entry.rnti, pdu.rnti);
  EXPECT_EQ(entry.source, UciEntry::Source::PucchF2);
  EXPECT_EQ(entry.harq.bit_offset, 0);
  EXPECT_EQ(entry.harq.n_bits, 4);
  EXPECT_EQ(entry.sr.bit_offset, 4);
  EXPECT_EQ(entry.sr.n_bits, 2);
  EXPECT_EQ(entry.csi1.bit_offset, 6);
  EXPECT_EQ(entry.csi1.n_bits, 5);
  EXPECT_EQ(entry.csi2.n_bits, 0);
  for (const UciPart* part : {&entry.harq, &entry.sr, &entry.csi1, &entry.csi2}) {
    EXPECT_EQ(part->detection.state, DetState::NotProcessed);
  }
}

// Silence without any noise, and levels far away from full scale.
TEST(PucchReceiver, AnyLevel) {
  const std::vector<PucchPdu> pdus = {test::format0_pdu(1, 0, 1), test::format0_pdu(2, 2, 1),
                                      test::format1_pdu(0),       test::format1_pdu(2, 4),
                                      test::format2_pdu(1, 1, 4), test::format2_pdu(2, 2, 9),
                                      test::format2_pdu(9, 2, 22)};
  const auto expect_finite = [](const UciEntry& entry) {
    EXPECT_TRUE(std::isfinite(entry.sinr_db));
    EXPECT_TRUE(std::isfinite(entry.rssi_dbfs));
    EXPECT_TRUE(std::isfinite(entry.harq.detection.margin_db));
    EXPECT_TRUE(std::isfinite(entry.sr.detection.margin_db));
  };
  std::mt19937_64 random(1);
  for (const PucchPdu& pdu : pdus) {
    const UciPart UciEntry::*const part = pdu.harq_bits != 0 ? &UciEntry::harq : &UciEntry::sr;
    const UciEntry silent = receive_all(ResourceGrid(2, kRb), {&pdu, 1})[0];
    EXPECT_EQ((silent.*part).detection.state, DetState::Dtx);
    EXPECT_LT((silent.*part).detection.margin_db, 0);
    expect_finite(silent);

    const User user{.pdu = pdu};
    const Uci uci = test::random_uci(user, random);
    for (const double level : {1e-6, 1e-3, 1.0, 1e3}) {
      ResourceGrid grid = noisy_grid(2, 0, random);
      send(user, uci, random, grid);
      for (size_t a = 0; a < 2; ++a) {
        for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
          for (cf32& value : grid.symbol(a, l)) {
            value *= static_cast<float>(level);
          }
        }
      }
      const UciEntry entry = receive_all(grid, {&pdu, 1})[0];
      EXPECT_EQ((entry.*part).detection.state, DetState::Present) << level;
      EXPECT_EQ(test::payload_bits(entry, entry.harq), uci.harq);
      expect_finite(entry);
      EXPECT_NEAR(static_cast<double>(entry.rssi_dbfs),
                  20 * std::log10(level) + 10 * std::log10(12.0 * pdu.n_rb), 0.1);
    }
  }
}

// Every m_CS of format 0 on every initial cyclic shift (phy.md 3.4), on one and two symbols.
TEST(PucchReceiver, AllHypothesesOfFormat0) {
  std::mt19937_64 random(2);
  for (const uint8_t n_symbols : std::array<uint8_t, 2>{1, 2}) {
    for (const uint16_t harq_bits : std::array<uint16_t, 3>{0, 1, 2}) {
      for (const uint8_t sr_bits : std::array<uint8_t, 2>{0, 1}) {
        if (harq_bits + sr_bits == 0) {
          continue;
        }
        for (uint8_t shift = 0; shift < 12; ++shift) {
          PucchPdu pdu = test::format0_pdu(n_symbols, harq_bits, sr_bits);
          pdu.initial_cyclic_shift = shift;
          pdu.hopping_id = static_cast<uint16_t>(85 * shift);
          for (unsigned value = 0; value < 4U >> (2 - harq_bits); ++value) {
            for (const bool sr : {false, true}) {
              Uci uci;
              for (unsigned i = harq_bits; i-- > 0;) {
                uci.harq.push_back(static_cast<uint8_t>(value >> i & 1));
              }
              uci.positive_sr = sr;
              if (sr && sr_bits == 0) {
                continue;
              }
              ResourceGrid grid = noisy_grid(1, 0.01, random);
              if (harq_bits != 0 || sr) {
                send({.pdu = pdu}, uci, random, grid);
              }
              const UciEntry entry = receive_all(grid, {&pdu, 1})[0];
              EXPECT_EQ(test::payload_bits(entry, entry.harq), uci.harq);
              if (sr_bits != 0) {
                EXPECT_EQ(test::payload_bits(entry, entry.sr).at(0), sr ? 1 : 0);
                EXPECT_EQ(entry.sr.detection.state,
                          harq_bits != 0 || sr ? DetState::Present : DetState::Dtx);
              }
            }
          }
        }
      }
    }
  }
}

// One ACK and two ACKs have the same cyclic shift, TS 38.213 V17.14.0 Tables 9.2.3-3 and 9.2.3-4:
// the receiver answers what it was asked for.
TEST(PucchReceiver, TheRequestTellsTheNumberOfBits) {
  std::mt19937_64 random(3);
  ResourceGrid grid = noisy_grid(1, 0.01, random);
  Uci ack;
  ack.harq = {1};
  send({.pdu = test::format0_pdu(2, 1)}, ack, random, grid);
  const PucchPdu one = test::format0_pdu(2, 1);
  const PucchPdu two = test::format0_pdu(2, 2);
  const UciEntry for_one = receive_all(grid, {&one, 1})[0];
  const UciEntry for_two = receive_all(grid, {&two, 1})[0];
  EXPECT_EQ(test::payload_bits(for_one, for_one.harq), (std::vector<uint8_t>{1}));
  EXPECT_EQ(test::payload_bits(for_two, for_two.harq), (std::vector<uint8_t>{1, 1}));
}

// The receiver does not tell UEs of format 1 apart: the resource blocks and symbols belong to the
// first one of the list. Its result is the one that it has alone.
TEST(PucchReceiver, OneUePerResourceOfFormat1) {
  std::mt19937_64 random(5);
  const auto at = [](uint8_t first_symbol, uint16_t prb, uint8_t shift, uint16_t hopping_id) {
    PucchPdu pdu = test::format1_pdu(2, 4);
    pdu.start_symbol = first_symbol;
    pdu.start_prb = prb;
    pdu.second_hop_prb = static_cast<uint16_t>(50 - prb);
    pdu.initial_cyclic_shift = shift;
    pdu.hopping_id = hopping_id;
    return pdu;
  };
  PucchPdu unusable = at(0, 7, 0, 0);
  unusable.occ_index = 1;
  PucchPdu format0 = test::format0_pdu(2, 1);
  format0.start_symbol = 0;
  format0.start_prb = 9;
  const std::vector<PucchPdu> pdus = {at(0, 3, 0, 0), at(0, 3, 6, 0),  // another shift
                                      at(0, 3, 0, 1),                  // another sequence
                                      at(4, 3, 0, 0),                  // other symbols
                                      at(0, 4, 0, 0),                  // another resource block
                                      unusable,       at(0, 7, 3, 0), format0, at(0, 9, 3, 0)};
  const std::vector<bool> valid = {true, false, false, true, true, false, true, true, true};
  ResourceGrid grid = noisy_grid(1, 0.1, random);
  Uci uci;
  uci.harq = {1, 0};
  send({.pdu = pdus[0]}, uci, random, grid);
  const std::vector<UciEntry> entries = receive_all(grid, pdus);
  for (size_t i = 0; i < pdus.size(); ++i) {
    EXPECT_EQ(entries[i].harq.detection.state == DetState::NotProcessed, !valid[i]) << i;
    EXPECT_EQ(test::shared_receiver().is_valid(i), valid[i]) << i;
  }
  EXPECT_EQ(entries[0].harq.detection.state, DetState::Present);
  EXPECT_EQ(test::payload_bits(entries[0], entries[0].harq), uci.harq);
  EXPECT_TRUE(same(entries[0], receive_all(grid, {&pdus[0], 1})[0]));
}

// The cyclic shifts of a cell hop together: a UE with another hopping identity is no neighbour, but
// interference.
TEST(PucchReceiver, NeighboursHaveTheSameHopping) {
  std::mt19937_64 random(6);
  std::vector<PucchPdu> pdus(2, test::format0_pdu(2, 1));
  pdus[1].initial_cyclic_shift = 3;
  pdus[1].hopping_id = 77;
  ResourceGrid grid = noisy_grid(1, 0.1, random);
  Uci uci;
  uci.harq = {1};
  send({.pdu = pdus[0]}, uci, random, grid);
  const UciEntry alone = receive_all(grid, {pdus.data(), 1})[0];
  EXPECT_TRUE(same(receive_all(grid, pdus)[0], alone));
  pdus[1].hopping_id = 0;
  EXPECT_FALSE(same(receive_all(grid, pdus)[0], alone));
}

// Two UEs that may use the same cyclic shift cannot be told apart, and no scheduler allows it. But
// what is taken for the signal of one of them is none of the other one, too: neither the signal
// itself nor what its delay leaves behind.
TEST(PucchReceiver, OneSignalIsNotTwo) {
  std::mt19937_64 random(7);
  std::vector<PucchPdu> pdus = {test::format0_pdu(2, 1), test::format0_pdu(2, 0, 1)};
  pdus[1].initial_cyclic_shift = 6;  // that of an ACK of the first one
  Uci sr;
  sr.positive_sr = true;
  constexpr int kTrials = 200;
  for (const double snr_db : {10.0, 20.0, 30.0}) {
    int found = 0;
    for (int trial = 0; trial < kTrials; ++trial) {
      ResourceGrid grid = noisy_grid(1, 1, random);
      send({.pdu = pdus[1], .snr_db = snr_db, .delay_ns = 500}, sr, random, grid);
      const std::vector<UciEntry> entries = receive_all(grid, pdus);
      found += entries[0].harq.detection.state == DetState::Present ? 1 : 0;
      found += entries[1].sr.detection.state == DetState::Present ? 1 : 0;
    }
    EXPECT_NEAR(found, kTrials, 4) << snr_db;
  }
}

// Strong DM-RS, but data with the scrambling of another UE: the codeword is the weaker criterion,
// and margin_db is its margin.
TEST(PucchReceiver, MarginOfFormat2IsThatOfTheWeakerCriterion) {
  std::mt19937_64 random(8);
  const PucchPdu asked = test::format2_pdu(2, 2, 4);
  PucchPdu other = asked;
  other.data_scrambling_id = 5;
  int absent = 0;
  for (int trial = 0; trial < 100; ++trial) {
    ResourceGrid grid = noisy_grid(1, 0.01, random);
    const Uci uci = test::random_uci({.pdu = other}, random);
    send({.pdu = other}, uci, random, grid);
    const Detection wrong = receive_all(grid, {&asked, 1})[0].harq.detection;
    const Detection right = receive_all(grid, {&other, 1})[0].harq.detection;
    EXPECT_EQ(right.state, DetState::Present);
    // A correlation of 1 is 6.6 dB above the level for 4 bits, 0.47 (phy.md 3.4).
    EXPECT_LT(right.margin_db, 7);
    EXPECT_EQ(wrong.state == DetState::Dtx, wrong.margin_db < 0);
    absent += wrong.state == DetState::Dtx ? 1 : 0;
  }
  EXPECT_GE(absent, 85);  // 5 % pass in noise
}

// The data elements are 1 without noise, and so is the channel: what equalize() makes of them is
// the conjugate of its estimate, which only the noise of the DM-RS disturbs.
TEST(PucchReceiver, EqualizerOfFormat2KnowsItsError) {
  struct Shape {
    uint8_t n_symbols;
    bool hopping;
  };
  std::mt19937_64 random(9);
  const auto channel = std::make_unique<detail::PucchChannel>();
  for (const Shape& shape : {Shape{1, false}, Shape{2, true}, Shape{2, false}}) {
    for (const uint16_t n_rb : {uint16_t{1}, uint16_t{4}}) {
      SCOPED_TRACE(testing::Message() << int{shape.n_symbols} << " symbols, hopping "
                                      << shape.hopping << ", " << n_rb << " RB");
      const PucchPdu pdu = test::format2_pdu(n_rb, shape.n_symbols, 4, 0, shape.hopping);
      detail::PucchLayout layout{};
      layout.slot = 8;
      layout.n_hops = shape.hopping ? 2 : 1;
      layout.n_symbols = shape.n_symbols;
      layout.first_crb = {pdu.start_prb, shape.hopping ? pdu.second_hop_prb : pdu.start_prb};
      layout.first_rb = layout.first_crb;
      for (const double noise_var : {1e-4, 1.0}) {
        constexpr int kTrials = 400;
        const size_t n_data = size_t{8} * n_rb * shape.n_symbols;
        std::vector<cf32> symbols(n_data);
        test::cf64 mean{};
        double error = 0;
        double claimed = 0;
        for (int trial = 0; trial < kTrials; ++trial) {
          ResourceGrid grid(1, kRb);
          for (const test::SymbolElements& sent :
               test::transmit(pdu, 8, test::random_uci({.pdu = pdu}, random))) {
            const std::span<cf32> to =
                grid.symbol(0, sent.symbol).subspan(sent.first_crb * kSubcarriersPerRb);
            for (size_t k = 0; k < sent.values.size(); ++k) {
              to[k] = k % 3 == 1 ? sent.values[k] + cf32(test::complex_normal(random, noise_var))
                                 : cf32{1, 0};
            }
          }
          detail::PucchChannel::Measured measured = channel->measure(grid, pdu, layout);
          const float variance = channel->equalize(grid, pdu, layout, measured, symbols);
          claimed += static_cast<double>(variance - measured.noise) / kTrials;
          for (const cf32 symbol : symbols) {
            mean += test::cf64(symbol) / static_cast<double>(n_data * kTrials);
            error += std::norm(test::cf64(symbol) - 1.0) / static_cast<double>(n_data * kTrials);
          }
        }
        if (noise_var < 1) {
          EXPECT_NEAR(std::abs(mean - 1.0), 0, 0.03);
        } else {
          // The error of the measured delay is not in it, which is the largest part for 1 RB.
          EXPECT_GT(claimed, error / 3);
          EXPECT_LT(claimed, error * 2);
        }
      }
    }
  }
}

// A full slot. Each result is that of a receiver that knows of this UE and its neighbours alone,
// whatever the order of the calls is; an invalid request changes nothing for the others.
TEST(PucchReceiver, FullSlot) {
  std::mt19937_64 random(4);
  std::vector<User> users;
  const auto add = [&](PucchPdu pdu, uint16_t first, uint16_t second) {
    pdu.start_prb = first;
    pdu.second_hop_prb = second;
    pdu.handle = static_cast<uint32_t>(users.size());
    users.push_back({.pdu = pdu, .snr_db = 0, .silent = users.size() % 5 == 4});
  };
  for (const uint8_t shift : std::array<uint8_t, 3>{0, 4, 8}) {  // three SRs in one resource block
    PucchPdu pdu = test::format0_pdu(2, 0, 1);
    pdu.initial_cyclic_shift = shift;
    add(pdu, 0, 50);
  }
  for (uint16_t i = 0; i < 6; ++i) {
    PucchPdu pdu = test::format0_pdu(2, 1 + i % 2, static_cast<uint8_t>(i / 3));
    pdu.start_symbol = static_cast<uint8_t>(2 * i);
    add(pdu, 1, 49);
  }
  for (uint8_t i = 0; i < 12; ++i) {  // one after the other in four pairs of resource blocks
    PucchPdu pdu = test::format1_pdu(1 + i % 2, 4);
    pdu.start_symbol = static_cast<uint8_t>(4 * (i % 3));
    pdu.initial_cyclic_shift = i;
    add(pdu, static_cast<uint16_t>(40 + i / 3), static_cast<uint16_t>(46 - i / 3));
  }
  for (uint16_t i = 0; i < 6; ++i) {
    PucchPdu pdu = test::format2_pdu(2, 2, i % 2 == 0 ? 4 : 14, 3);
    pdu.start_symbol = static_cast<uint8_t>(2 * i);
    add(pdu, 2, 47);
  }
  PucchPdu wide = test::format2_pdu(16, 2, 100, 100);
  add(wide, 8, 24);
  PucchPdu invalid = test::format1_pdu(2);
  invalid.occ_index = 3;
  add(invalid, 5, 45);
  const size_t n_invalid = users.size() - 1;
  while (users.size() < kMaxPucch) {
    add(test::format0_pdu(1, 1), static_cast<uint16_t>(6 + users.size() % 2), 0);
    users.back().pdu.start_symbol = static_cast<uint8_t>(users.size() % 14);
  }

  ResourceGrid grid = noisy_grid(2, 0.02, random);
  std::vector<PucchPdu> pdus;
  std::vector<Uci> sent;
  for (size_t i = 0; i < users.size(); ++i) {
    pdus.push_back(users[i].pdu);
    sent.push_back(test::random_uci({.pdu = pdus[i]}, random));
    if (!users[i].silent && i != n_invalid) {
      send(users[i], sent[i], random, grid);
    }
  }
  const std::vector<UciEntry> entries = receive_all(grid, pdus);
  for (size_t i = 0; i < pdus.size(); ++i) {
    SCOPED_TRACE(i);
    EXPECT_EQ(entries[i].handle, i);
    const UciPart& part = pdus[i].harq_bits != 0 ? entries[i].harq : entries[i].sr;
    if (i == n_invalid) {
      EXPECT_EQ(part.detection.state, DetState::NotProcessed);
      continue;
    }
    if (users[i].silent) {
      EXPECT_EQ(part.detection.state, DetState::Dtx);
      continue;
    }
    ASSERT_EQ(part.detection.state, DetState::Present);
    EXPECT_EQ(test::payload_bits(entries[i], entries[i].harq), sent[i].harq);
    EXPECT_EQ(test::payload_bits(entries[i], entries[i].csi1), sent[i].csi1);
  }

  PucchReceiver& receiver = test::shared_receiver();
  receiver.start(grid, 0, {0, 0, 8}, pdus);
  EXPECT_FALSE(receiver.is_valid(n_invalid));
  EXPECT_TRUE(receiver.is_valid(0));
  for (size_t i = pdus.size(); i-- > 0;) {
    EXPECT_TRUE(same(receiver.receive(i), entries[i])) << i;
    EXPECT_TRUE(same(receiver.receive(i), entries[i])) << i;
  }
  pdus.erase(pdus.begin() + static_cast<std::ptrdiff_t>(n_invalid));
  const std::vector<UciEntry> without = receive_all(grid, pdus);
  for (size_t i = 0; i < pdus.size(); ++i) {
    EXPECT_TRUE(same(without[i], entries[i < n_invalid ? i : i + 1])) << i;
  }
}

}  // namespace
}  // namespace gstack::phy
