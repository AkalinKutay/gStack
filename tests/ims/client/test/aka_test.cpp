#include "tests/ims/client/aka.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <variant>

#include "tests/ims/client/test/milenage_vectors.h"
#include "tests/ims/client/text.h"

namespace gstack::ims_client {
namespace {

template <size_t N>
std::array<uint8_t, N> hex(std::string_view text) {
  std::array<uint8_t, N> bytes{};
  EXPECT_TRUE(from_hex(text, bytes)) << text;
  return bytes;
}

// AUTN = SQN ^ AK || AMF || MAC-A (TS 33.102, 6.3.2), built from the published values.
Block autn_of(const MilenageSet& set) {
  Block autn{};
  const auto sqn = hex<6>(set.sqn);
  const auto ak = hex<6>(set.f5);
  for (size_t i = 0; i < sqn.size(); ++i) autn[i] = sqn[i] ^ ak[i];
  std::ranges::copy(hex<2>(set.amf), autn.begin() + 6);
  std::ranges::copy(hex<8>(set.f1), autn.begin() + 8);
  return autn;
}

uint64_t number(std::string_view sqn) { return *parse_number<uint64_t>(sqn, 16); }

TEST(Milenage, MatchesAllSetsOfTs35208) {
  for (const MilenageSet& set : kMilenageSets) {
    const Block k = hex<16>(set.k);
    const Block opc = Milenage::derive_opc(k, hex<16>(set.op));
    EXPECT_EQ(to_hex(opc), set.opc);
    const Milenage milenage(k, opc);
    const Milenage::Response response = milenage.respond(hex<16>(set.rand));
    EXPECT_EQ(to_hex(response.res), set.f2);
    EXPECT_EQ(to_hex(response.ck), set.f3);
    EXPECT_EQ(to_hex(response.ik), set.f4);
    EXPECT_EQ(to_hex(response.ak), set.f5);
    EXPECT_EQ(to_hex(response.ak_star), set.f5_star);
    const Milenage::Codes codes =
        milenage.authenticate(hex<16>(set.rand), hex<6>(set.sqn), hex<2>(set.amf));
    EXPECT_EQ(to_hex(codes.mac_a), set.f1);
    EXPECT_EQ(to_hex(codes.mac_s), set.f1_star);
  }
}

TEST(Usim, AnswersAFreshChallenge) {
  const MilenageSet& set = kMilenageSets[0];
  Usim sim(hex<16>(set.k), hex<16>(set.opc), number(set.sqn) - 32);
  const Usim::Outcome outcome = sim.authenticate(hex<16>(set.rand), autn_of(set));
  const auto* keys = std::get_if<Usim::Success>(&outcome);
  ASSERT_NE(keys, nullptr);
  EXPECT_EQ(to_hex(keys->res), set.f2);
  EXPECT_EQ(to_hex(keys->ck), set.f3);
  EXPECT_EQ(to_hex(keys->ik), set.f4);
  EXPECT_EQ(to_hex(keys->amf), set.amf);
  EXPECT_EQ(sim.sqn(), number(set.sqn));
}

TEST(Usim, FindsAWrongMac) {
  const MilenageSet& set = kMilenageSets[0];
  Block autn = autn_of(set);
  autn.back() ^= 1;
  Usim sim(hex<16>(set.k), hex<16>(set.opc), number(set.sqn) - 32);
  EXPECT_TRUE(std::holds_alternative<Usim::MacFailure>(sim.authenticate(hex<16>(set.rand), autn)));
  EXPECT_EQ(sim.sqn(), number(set.sqn) - 32);
}

// The key of set 1 with RAND 00112233..., AMF 0000 and SQN 0x20; SQN_MS is 0x1000. Values from a
// separate Python implementation (cryptography, AES-ECB) that reproduces set 1.
TEST(Usim, ReportsItsSequenceNumberInAuts) {
  Usim sim(hex<16>(kMilenageSets[0].k), hex<16>(kMilenageSets[0].opc), 0x1000);
  const Usim::Outcome outcome = sim.authenticate(hex<16>("00112233445566778899aabbccddeeff"),
                                                 hex<16>("3cbc31a4300700003a850e85e014e120"));
  const auto* failure = std::get_if<Usim::SyncFailure>(&outcome);
  ASSERT_NE(failure, nullptr);
  EXPECT_EQ(to_hex(failure->auts), "5161904a3338baea14333048b363");
  EXPECT_EQ(sim.sqn(), 0x1000U);
}

// TS 33.102, 6.3.3: MAC-S always covers the AMF 0, so the same challenge with the AMF b9b9 (MAC-A
// from the same Python implementation) gives the same AUTS.
TEST(Usim, TheAutsDoesNotDependOnTheAmf) {
  Usim sim(hex<16>(kMilenageSets[0].k), hex<16>(kMilenageSets[0].opc), 0x1000);
  const Usim::Outcome outcome = sim.authenticate(hex<16>("00112233445566778899aabbccddeeff"),
                                                 hex<16>("3cbc31a43007b9b950f1659fd6e393b2"));
  const auto* failure = std::get_if<Usim::SyncFailure>(&outcome);
  ASSERT_NE(failure, nullptr);
  EXPECT_EQ(to_hex(failure->auts), "5161904a3338baea14333048b363");
}

// The sequence numbers alone; Milenage itself is checked above.
class UsimSequence : public testing::Test {
 protected:
  bool accepts(uint64_t sqn) {
    Sqn bytes{};
    for (size_t i = 0; i < bytes.size(); ++i) {
      bytes[bytes.size() - 1 - i] = static_cast<uint8_t>(sqn >> (8 * i) & 0xFF);
    }
    const Block rand{};
    const Sqn ak = milenage_.respond(rand).ak;
    const Mac mac = milenage_.authenticate(rand, bytes, {}).mac_a;
    Block autn{};
    for (size_t i = 0; i < bytes.size(); ++i) autn[i] = bytes[i] ^ ak[i];
    std::ranges::copy(mac, autn.begin() + 8);
    return std::holds_alternative<Usim::Success>(sim_.authenticate(rand, autn));
  }

  const Milenage milenage_{Block{1}, Block{2}};
  Usim sim_{Block{1}, Block{2}, 0};
};

// TS 33.102, Annex C.2.2: each IND has its own counter, so vectors may arrive out of order.
TEST_F(UsimSequence, KeepsOneCounterPerIndex) {
  constexpr uint64_t kSeq = 32;  // SQN = SEQ || IND, IND has 5 bits
  EXPECT_TRUE(accepts(5 * kSeq + 1));
  EXPECT_FALSE(accepts(5 * kSeq + 1));
  EXPECT_FALSE(accepts(4 * kSeq + 1));
  EXPECT_TRUE(accepts(4 * kSeq + 2));
  EXPECT_EQ(sim_.sqn(), 5 * kSeq + 1);
  EXPECT_TRUE(accepts(6 * kSeq + 1));
  EXPECT_EQ(sim_.sqn(), 6 * kSeq + 1);
}

// Annex C.2.1 with the delta of C.3.2.
TEST_F(UsimSequence, RefusesAJumpAboveDelta) {
  constexpr uint64_t kDelta = uint64_t{1} << 28;
  EXPECT_FALSE(accepts((kDelta + 1) << 5));
  EXPECT_TRUE(accepts(kDelta << 5));
}

}  // namespace
}  // namespace gstack::ims_client
