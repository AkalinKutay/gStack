#include "ran/rrc/ue/keys.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <initializer_list>
#include <random>
#include <string>

#include "tests/ran/rrc_codec/support.h"
#include "tests/ran/rrc_ue/reference_keys.h"

namespace gstack::ran::rrc::test {
namespace {

crypto::Key256 key_of(const KeyOctets& octets) {
  return crypto::Key256(std::span<const uint8_t, 32>(octets));
}
KeyOctets octets_of(const crypto::Key256& key) {
  KeyOctets octets{};
  std::copy(key.bytes().begin(), key.bytes().end(), octets.begin());
  return octets;
}
KeyOctets random_key(std::mt19937& random) {
  KeyOctets key{};
  for (uint8_t& octet : key) octet = static_cast<uint8_t>(random());
  return key;
}

// 128-EIA2, TS 33.401 V17.7.0 C.2.2
TEST(ReferenceKeys, AgreeWithTheTestSetOfTheStandard) {
  const HalfKey key{0xD3, 0xC5, 0xD5, 0x92, 0x32, 0x7F, 0xB1, 0x1C,
                    0x40, 0x35, 0xC6, 0x68, 0x0A, 0xF8, 0xC6, 0xD1};
  const std::array<uint8_t, 8> message{0x48, 0x45, 0x83, 0xD5, 0xAF, 0xE0, 0x82, 0xAE};
  EXPECT_EQ(nia2(key, 0x398A59B4, 0x1A, 1, message), 0xB93787E6U);
}

TEST(Keys, AreThoseOfTheUe) {
  std::mt19937 random(7);
  CellConfig cell = make_test_cell(20);
  for (int i = 0; i < 50; ++i) {
    const KeyOctets k_gnb = random_key(random);
    const auto nea = static_cast<uint8_t>(random() % 3);
    const auto nia = static_cast<uint8_t>(1 + random() % 2);
    cell.phy.phys_cell_id = static_cast<uint16_t>(random() % 1008);
    cell.phy.ssb_arfcn = static_cast<uint32_t>(600'000 + random() % 100'000);
    cell.nr_cell_identity = (uint64_t{random()} << 8 | random() % 256) & ((uint64_t{1} << 36) - 1);
    const AsKeys expected = as_keys(k_gnb, nea, nia);
    const SecurityAlgorithms algorithms{static_cast<NeaId>(nea), static_cast<NiaId>(nia)};
    const BearerSecurity srb = BearerSecurity::of_srb(key_of(k_gnb), algorithms, false);
    EXPECT_EQ(srb.config().k_enc, expected.rrc_enc);
    EXPECT_EQ(srb.config().k_int, expected.rrc_int);
    EXPECT_FALSE(srb.config().cipher);
    EXPECT_TRUE(srb.config().integrity);
    const BearerSecurity drb = BearerSecurity::of_drb(key_of(k_gnb), algorithms, true, false);
    EXPECT_EQ(drb.config().k_enc, expected.up_enc);
    EXPECT_EQ(drb.config().k_int, expected.up_int);
    EXPECT_TRUE(drb.config().cipher);
    EXPECT_FALSE(drb.config().integrity);
    EXPECT_EQ(octets_of(next_k_gnb(key_of(k_gnb), cell)),
              horizontal_key(k_gnb, cell.phy.phys_cell_id, cell.phy.ssb_arfcn));
    const auto c_rnti = static_cast<Rnti>(random());
    const AsKeys nia2_keys = as_keys(k_gnb, 0, 2);
    EXPECT_EQ(rrc::short_mac_i(key_of(k_gnb), NiaId::Nia2, cell, c_rnti),
              short_mac_i(nia2_keys.rrc_int, cell.phy.phys_cell_id, cell.nr_cell_identity, c_rnti));
  }
}

// TS 33.501 6.7.3.0: the first of the gNB that the UE has.
TEST(Algorithms, FollowTheOrderOfTheConfiguration) {
  RrcConfig config{};
  const auto set = [&](std::initializer_list<NeaId> nea, std::initializer_list<NiaId> nia) {
    config.cipher_order.clear();
    config.integrity_order.clear();
    for (const NeaId id : nea) config.cipher_order.push_back(id);
    for (const NiaId id : nia) config.integrity_order.push_back(id);
  };
  const auto choose = [&](uint16_t nea_mask, uint16_t nia_mask) -> std::string {
    const auto chosen = choose_algorithms(config, {.nea_mask = nea_mask, .nia_mask = nia_mask});
    if (!chosen) return "none";
    return std::to_string(static_cast<int>(chosen->nea)) +
           std::to_string(static_cast<int>(chosen->nia));
  };
  constexpr uint16_t k1 = 0x8000, k2 = 0x4000, k3 = 0x2000;
  set({NeaId::Nea2, NeaId::Nea1}, {NiaId::Nia2, NiaId::Nia1});
  EXPECT_EQ(choose(k1 | k2 | k3, k1 | k2 | k3), "22");
  EXPECT_EQ(choose(k1, k2), "12");
  EXPECT_EQ(choose(k2, k1), "21");
  EXPECT_EQ(choose(k3, k2), "none") << "without NEA0 in the list no connection goes unciphered";
  EXPECT_EQ(choose(0, k2), "none");
  EXPECT_EQ(choose(k2, 0), "none");
  EXPECT_EQ(choose(k2, k3), "none");
  set({NeaId::Nea1, NeaId::Nea2, NeaId::Nea0}, {NiaId::Nia1, NiaId::Nia2});
  EXPECT_EQ(choose(k1 | k2, k1 | k2), "11");
  EXPECT_EQ(choose(0, k1), "01");
  // The gNB does not have them yet; they are passed over.
  set({NeaId::Nea3, NeaId::Nea2}, {NiaId::Nia3, NiaId::Nia2});
  EXPECT_EQ(choose(k2 | k3, k2 | k3), "22");
  EXPECT_EQ(choose(k3, k2), "none");
  // TS 38.331 5.3.1.2: NIA0 goes with NEA0.
  set({NeaId::Nea2}, {NiaId::Nia2, NiaId::Nia0});
  EXPECT_EQ(choose(k2, k2), "22");
  EXPECT_EQ(choose(k2, 0), "00");
}

}  // namespace
}  // namespace gstack::ran::rrc::test
