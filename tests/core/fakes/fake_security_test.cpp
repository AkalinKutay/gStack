#include "tests/core/fakes/fake_security.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <memory>
#include <set>
#include <vector>

namespace gstack::core::fakes {
namespace {

// AUTHENTICATION RESPONSE header and some octets (TS 24.501 table 9.7.1: 0x57)
const Bytes kMessage = {0x7E, 0x00, 0x57, 0x2D, 0x10, 0x01, 0x02, 0x03};

class FakeSecurityTest : public testing::Test {
 protected:
  void SetUp() override {
    fake_security() = {};
    kamf_ = key(0x5A);
  }
  // All octets `value`, except the first.
  static Key256 key(uint8_t value, uint8_t first) {
    Key256 out;
    std::fill_n(out.data(), out.size(), value);
    out.data()[0] = first;
    return out;
  }
  static Key256 key(uint8_t value) { return key(value, value); }
  static NasPduBuffer buffer(const Bytes& message) {
    NasPduBuffer out;
    out.data.resize(NasPduBuffer::kHeadroom + message.size());
    std::copy(message.begin(), message.end(), out.data.begin() + NasPduBuffer::kHeadroom);
    return out;
  }
  static Bytes bytes(BytesView view) { return {view.begin(), view.end()}; }

  Key256 kamf_;
};

TEST_F(FakeSecurityTest, DownlinkMessagesHaveTheStandardLayoutAndReachTheUe) {
  NasSecurityContext amf(3, kamf_, IntegrityAlg::nia2, CipherAlg::nea2);
  FakeNasUe ue(kamf_, IntegrityAlg::nia2, CipherAlg::nea2);
  const std::array headers = {SecurityHeader::integrity_new_context,
                              SecurityHeader::integrity_ciphered, SecurityHeader::integrity};
  for (size_t i = 0; i < headers.size(); ++i) {
    NasPduBuffer message = buffer(kMessage);
    const Result<BytesView> sent = amf.protect(message, headers[i]);
    ASSERT_TRUE(sent);
    const Bytes pdu = bytes(sent.value());
    ASSERT_EQ(pdu.size(), 7 + kMessage.size());
    EXPECT_EQ(pdu[0], 0x7E);
    EXPECT_EQ(pdu[1], static_cast<uint8_t>(headers[i]));
    EXPECT_EQ(pdu[6], i);  // sequence number: the DL COUNT starts at 0
    const bool readable = std::equal(kMessage.begin(), kMessage.end(), pdu.begin() + 7);
    EXPECT_EQ(readable, headers[i] != SecurityHeader::integrity_ciphered);

    const auto received = ue.unprotect(pdu);
    ASSERT_TRUE(received);
    EXPECT_TRUE(received->integrity_verified);
    EXPECT_EQ(received->header, headers[i]);
    EXPECT_EQ(received->dl_count, i);
    EXPECT_EQ(received->plain, kMessage);
  }
  ASSERT_EQ(fake_security().nas.size(), 3U);
  EXPECT_TRUE(fake_security().nas[1].downlink);
  EXPECT_EQ(fake_security().nas[1].ngksi, 3);
  EXPECT_EQ(fake_security().nas[1].plain, kMessage);
}

TEST_F(FakeSecurityTest, AnUplinkMessageIsAcceptedOnce) {
  NasSecurityContext amf(0, kamf_, IntegrityAlg::nia2, CipherAlg::nea1);
  FakeNasUe ue(kamf_, IntegrityAlg::nia2, CipherAlg::nea1);
  Bytes first = ue.protect(kMessage, SecurityHeader::integrity_ciphered_new_context);
  Bytes second = ue.protect(kMessage, SecurityHeader::integrity_ciphered);
  Bytes replay = first;
  const Bytes untouched = replay;

  for (Bytes* pdu : {&first, &second}) {
    const Result<UnprotectedNas> received = amf.unprotect(*pdu);
    ASSERT_TRUE(received);
    EXPECT_TRUE(received.value().integrity_verified);
    EXPECT_EQ(bytes(received.value().plain), kMessage);
    EXPECT_EQ(received.value().plain.data(), pdu->data() + 7);
  }
  EXPECT_EQ(amf.last_ul_count(), 1U);

  const Result<UnprotectedNas> again = amf.unprotect(replay);
  ASSERT_TRUE(again);
  EXPECT_FALSE(again.value().integrity_verified);
  EXPECT_EQ(replay, untouched);
  EXPECT_EQ(amf.last_ul_count(), 1U);
}

TEST_F(FakeSecurityTest, AWrongKeyOrAChangedOctetFailsTheMac) {
  Key256 other = kamf_;
  other.data()[31] ^= 1;
  NasSecurityContext amf(0, kamf_, IntegrityAlg::nia1, CipherAlg::nea0);
  Bytes foreign = FakeNasUe(other, IntegrityAlg::nia1, CipherAlg::nea0)
                      .protect(kMessage, SecurityHeader::integrity);
  EXPECT_FALSE(amf.unprotect(foreign).value().integrity_verified);

  const Bytes good = FakeNasUe(kamf_, IntegrityAlg::nia1, CipherAlg::nea0)
                         .protect(kMessage, SecurityHeader::integrity);
  for (size_t i = 2; i < good.size(); ++i) {
    Bytes changed = good;
    changed[i] ^= 0x40;
    EXPECT_FALSE(amf.unprotect(changed).value().integrity_verified) << "octet " << i;
  }
  Bytes copy = good;
  EXPECT_TRUE(amf.unprotect(copy).value().integrity_verified);
}

TEST_F(FakeSecurityTest, AMessageSentBackToItsSenderFailsTheMac) {
  // DIRECTION is an input of the MAC (TS 24.501 4.4.3.3): same key, same COUNT 0.
  NasSecurityContext amf(0, kamf_, IntegrityAlg::nia2, CipherAlg::nea0);
  FakeNasUe ue(kamf_, IntegrityAlg::nia2, CipherAlg::nea0);
  NasPduBuffer message = buffer(kMessage);
  Bytes downlink = bytes(amf.protect(message, SecurityHeader::integrity).value());
  const Bytes uplink = ue.protect(kMessage, SecurityHeader::integrity);
  EXPECT_NE(downlink, uplink);
  EXPECT_FALSE(amf.unprotect(downlink).value().integrity_verified);
  EXPECT_FALSE(ue.unprotect(uplink)->integrity_verified);
}

TEST_F(FakeSecurityTest, HeadersOpenWithoutAContext) {
  FakeNasUe ue(kamf_, IntegrityAlg::nia2, CipherAlg::nea2);
  for (const SecurityHeader header :
       {SecurityHeader::integrity, SecurityHeader::integrity_ciphered}) {
    Bytes pdu = ue.protect(kMessage, header);
    const Bytes sent = pdu;
    const Result<UnprotectedNas> opened = open_unverified(pdu);
    ASSERT_TRUE(opened);
    EXPECT_EQ(opened.value().header, header);
    EXPECT_FALSE(opened.value().integrity_verified);
    EXPECT_EQ(opened.value().ul_count, 0U);
    EXPECT_EQ(opened.value().plain.data(), pdu.data() + 7);
    EXPECT_EQ(bytes(opened.value().plain) == kMessage, header == SecurityHeader::integrity);
    EXPECT_EQ(pdu, sent);  // unprotect() can still follow
  }
  Bytes plain = kMessage;
  EXPECT_EQ(bytes(open_unverified(plain).value().plain), kMessage);
  Bytes session_message = {0x2E, 0x01, 0x01, 0xC1};
  EXPECT_EQ(open_unverified(session_message).error().code, Errc::parse_error);
}

TEST_F(FakeSecurityTest, TheSequenceNumberWrapsIntoTheOverflowCounter) {
  // COUNT = overflow counter (16 bits) || sequence number (8 bits): TS 24.501 4.4.3.1
  NasSecurityContext amf(0, kamf_, IntegrityAlg::nia2, CipherAlg::nea2);
  FakeNasUe ue(kamf_, IntegrityAlg::nia2, CipherAlg::nea2);
  for (uint32_t count = 0; count < 600; ++count) {
    Bytes pdu = ue.protect(kMessage, SecurityHeader::integrity_ciphered);
    if (count % 7 == 3) {
      continue;  // lost on the way
    }
    const Result<UnprotectedNas> received = amf.unprotect(pdu);
    ASSERT_TRUE(received);
    ASSERT_TRUE(received.value().integrity_verified) << count;
    ASSERT_EQ(received.value().ul_count, count);
  }
  EXPECT_FALSE(amf.needs_rekey());
}

TEST_F(FakeSecurityTest, NullIntegrityHasAZeroMacThatIsNotChecked) {
  NasSecurityContext amf(0, kamf_, IntegrityAlg::nia0, CipherAlg::nea0);
  NasPduBuffer message = buffer(kMessage);
  const Bytes pdu = bytes(amf.protect(message, SecurityHeader::integrity).value());
  EXPECT_EQ(Bytes(pdu.begin() + 2, pdu.begin() + 6), Bytes(4, 0));
  Bytes uplink = FakeNasUe(kamf_, IntegrityAlg::nia0, CipherAlg::nea0)
                     .protect(kMessage, SecurityHeader::integrity);
  uplink[2] = 0xFF;
  EXPECT_TRUE(amf.unprotect(uplink).value().integrity_verified);
}

TEST_F(FakeSecurityTest, TheContainerOfAnInitialMessageIsDecipheredWithItsCount) {
  NasSecurityContext amf(0, kamf_, IntegrityAlg::nia2, CipherAlg::nea2);
  FakeNasUe ue(kamf_, IntegrityAlg::nia2, CipherAlg::nea2);
  ue.protect(kMessage, SecurityHeader::integrity);  // the container below belongs to COUNT 1
  const Bytes container = ue.cipher_container(kMessage);
  EXPECT_NE(container, kMessage);
  Bytes outer = {0x7E, 0x00, 0x4C, 0x71};
  outer.insert(outer.end(), container.begin(), container.end());
  Bytes pdu = ue.protect(outer, SecurityHeader::integrity);
  const Result<UnprotectedNas> received = amf.unprotect(pdu);
  ASSERT_TRUE(received.value().integrity_verified);
  ASSERT_EQ(received.value().ul_count, 1U);
  EXPECT_EQ(amf.decipher_container(container, received.value().ul_count), kMessage);
}

TEST_F(FakeSecurityTest, MalformedMessagesAreErrors) {
  NasSecurityContext amf(0, kamf_, IntegrityAlg::nia2, CipherAlg::nea2);
  Bytes plain = kMessage;
  const Result<UnprotectedNas> result = amf.unprotect(plain);
  ASSERT_TRUE(result);
  EXPECT_EQ(result.value().header, SecurityHeader::plain);
  EXPECT_FALSE(result.value().integrity_verified);
  EXPECT_EQ(bytes(result.value().plain), kMessage);

  std::vector<Bytes> malformed = {
      {},
      {0x7E, 0x00},
      {0x2E, 0x01, 0x01, 0xC1},                       // 5GSM
      {0x7E, 0x05, 0, 0, 0, 0, 0, 0x7E, 0x00, 0x57},  // reserved header type
      {0x7E, 0x02, 0, 0, 0, 0, 0, 0x7E, 0x00}};       // too short
  for (Bytes& pdu : malformed) {
    const Result<UnprotectedNas> bad = amf.unprotect(pdu);
    ASSERT_FALSE(bad);
    EXPECT_EQ(bad.error().code, Errc::parse_error);
  }
}

TEST_F(FakeSecurityTest, CountsNearTheEndAskForANewKey) {
  // The counts have 24 bits.
  fake_security().first_nas_count = 0xFFFFFF;
  NasSecurityContext amf(0, kamf_, IntegrityAlg::nia2, CipherAlg::nea2);
  EXPECT_TRUE(amf.needs_rekey());
  NasPduBuffer last = buffer(kMessage);
  EXPECT_TRUE(amf.protect(last, SecurityHeader::integrity));
  NasPduBuffer over = buffer(kMessage);
  const Result<BytesView> refused = amf.protect(over, SecurityHeader::integrity);
  ASSERT_FALSE(refused);
  EXPECT_EQ(refused.error().code, Errc::out_of_range);
}

TEST_F(FakeSecurityTest, NasFaultsAreInjected) {
  NasSecurityContext amf(0, kamf_, IntegrityAlg::nia2, CipherAlg::nea2);
  fake_security().protect.fail(Errc::internal);
  fake_security().unprotect.fail(Errc::parse_error);
  NasPduBuffer message = buffer(kMessage);
  EXPECT_EQ(amf.protect(message, SecurityHeader::integrity).error().code, Errc::internal);
  Bytes pdu = kMessage;
  EXPECT_EQ(amf.unprotect(pdu).error().code, Errc::parse_error);
  EXPECT_TRUE(amf.protect(message, SecurityHeader::integrity));
}

TEST_F(FakeSecurityTest, MisuseOfAContextAborts) {
  NasSecurityContext amf(0, kamf_, IntegrityAlg::nia2, CipherAlg::nea2);
  NasPduBuffer message = buffer(kMessage);
  NasPduBuffer empty;
  EXPECT_DEATH((void)amf.protect(message, SecurityHeader::plain), "plain message");
  EXPECT_DEATH((void)amf.protect(message, SecurityHeader::integrity_ciphered_new_context),
               "SECURITY MODE COMPLETE");
  EXPECT_DEATH((void)amf.protect(empty, SecurityHeader::integrity), "headroom");
  // A retransmission in the same buffer would cipher the message twice.
  NasPduBuffer used = buffer(kMessage);
  ASSERT_TRUE(amf.protect(used, SecurityHeader::integrity_ciphered));
  EXPECT_DEATH((void)amf.protect(used, SecurityHeader::integrity_ciphered), "protected before");
  const NasSecurityContext moved = std::move(amf);
  EXPECT_EQ(moved.ngksi(), 0);
  // NOLINTNEXTLINE(bugprone-use-after-move): the point of the test
  EXPECT_DEATH((void)amf.protect(message, SecurityHeader::integrity), "moved-from");
}

// Keys have no order; the tests may look at their octets.
template <size_t N>
Bytes octets(const crypto::SecretBytes<N>& secret) {
  return {secret.data(), secret.data() + N};
}

TEST_F(FakeSecurityTest, KeysDependOnEveryInput) {
  const Key128 a;
  Key128 b;
  b.data()[0] = 1;
  const Rand rand{};
  Rand rand2{};
  rand2.v[15] = 1;
  const std::array<uint8_t, 6> sqn{};
  const std::array<uint8_t, 6> sqn2{0, 0, 0, 0, 0, 1};
  const Bytes res(8, 1);
  const Bytes res2(4, 1);
  EXPECT_EQ((std::set{octets(derive_kausf(a, b, "x", sqn)), octets(derive_kausf(b, a, "x", sqn)),
                      octets(derive_kausf(a, b, "y", sqn)), octets(derive_kausf(a, b, "x", sqn2))})
                .size(),
            4U);
  EXPECT_EQ(
      (std::set{octets(derive_res_star(a, b, "x", rand, res)),
                octets(derive_res_star(b, a, "x", rand, res)),
                octets(derive_res_star(a, b, "y", rand, res)),
                octets(derive_res_star(a, b, "x", rand2, res)),
                octets(derive_res_star(a, b, "x", rand, res2)), octets(derive_hres_star(rand, a)),
                octets(derive_hres_star(rand2, a)), octets(derive_hres_star(rand, b))})
          .size(),
      8U);
  const Key256 k;
  const Key256 k2 = key(0, 1);
  const Supi one{"001010000000001"};
  const Supi two{"001010000000002"};
  const NasSecurityContext nas(0, k, IntegrityAlg::nia2, CipherAlg::nea2);
  EXPECT_EQ((std::set{octets(derive_kseaf(k, "x")), octets(derive_kseaf(k2, "x")),
                      octets(derive_kseaf(k, "y")), octets(derive_kamf(k, one, 0)),
                      octets(derive_kamf(k2, one, 0)), octets(derive_kamf(k, two, 0)),
                      octets(derive_kamf(k, one, 1)), octets(nas.derive_kgnb(0)),
                      octets(nas.derive_kgnb(1))})
                .size(),
            9U);
  EXPECT_EQ(derive_kseaf(k, "x"), derive_kseaf(k, "x"));
}

AkaKeys aka_keys(AkaKind kind, size_t k, size_t opc, uint8_t res_len) {
  AkaKeys keys;
  keys.kind = kind;
  keys.k.resize(k);
  keys.opc.resize(opc);
  keys.res_len = res_len;
  return keys;
}

TEST_F(FakeSecurityTest, AkaDependsOnItsInputsLikeTheRealFunctions) {
  AkaKeys keys;
  ASSERT_TRUE(keys.k.assign(Bytes(16, 1)) && keys.opc.assign(Bytes(16, 2)));
  const Result<std::unique_ptr<AkaAlgorithm>> made = make_aka(keys);
  ASSERT_TRUE(made);
  const AkaAlgorithm& home = *made.value();
  const FakeAka usim(keys);
  Rand rand;
  rand.v.fill(7);

  const AkaVector vector = home.generate(rand, 0x20, 0x8000);
  EXPECT_EQ(vector.res.size(), 8U);
  // f2 to f5 do not know SQN and AMF: the USIM finds the SQN with them.
  const AkaVector probe = usim.generate(rand, 0, 0);
  EXPECT_EQ(probe.ak, vector.ak);
  EXPECT_EQ(probe.ck, vector.ck);
  EXPECT_NE(probe.mac_a, vector.mac_a);
  EXPECT_EQ(usim.generate(rand, 0x20, 0x8000).mac_a, vector.mac_a);

  const Sqn sqn_ms = 0xABCDEF012345;
  Auts auts = usim.make_auts(rand, sqn_ms);
  EXPECT_EQ(home.resync(rand, auts).sqn_ms, sqn_ms);
  EXPECT_TRUE(home.resync(rand, auts).mac_s_valid);
  auts.v[13] ^= 1;
  EXPECT_EQ(home.resync(rand, auts).sqn_ms, sqn_ms);
  EXPECT_FALSE(home.resync(rand, auts).mac_s_valid);

  ASSERT_EQ(fake_security().generated.size(), 3U);
  EXPECT_EQ(fake_security().generated[0].sqn, 0x20U);
  EXPECT_EQ(fake_security().generated[0].amf_field, 0x8000);
  EXPECT_EQ(fake_security().resyncs.size(), 4U);
}

TEST_F(FakeSecurityTest, AkaKeySizesAreChecked) {
  // core-network.md 4.4: K 16 or 32, OPc 16, TOPc 32 octets
  struct Case {
    AkaKind kind;
    size_t k, opc;
    uint8_t res_len;
    bool valid;
  };
  for (const Case& c :
       {Case{AkaKind::milenage, 16, 16, 8, true}, Case{AkaKind::milenage, 32, 16, 8, false},
        Case{AkaKind::milenage, 16, 32, 8, false}, Case{AkaKind::milenage, 16, 16, 16, false},
        Case{AkaKind::tuak, 16, 32, 4, true}, Case{AkaKind::tuak, 32, 32, 16, true},
        Case{AkaKind::tuak, 16, 16, 8, false}, Case{AkaKind::tuak, 16, 32, 5, false}}) {
    const auto made = make_aka(aka_keys(c.kind, c.k, c.opc, c.res_len));
    EXPECT_EQ(static_cast<bool>(made), c.valid);
    if (made) {
      EXPECT_EQ(made.value()->generate({}, 0, 0).res.size(), c.res_len);
    }
  }
  fake_security().make_aka.fail(Errc::internal);
  EXPECT_EQ(make_aka(aka_keys(AkaKind::milenage, 16, 16, 8)).error().code, Errc::internal);
}

TEST_F(FakeSecurityTest, SuciIsDeconcealedWithItsKey) {
  const Supi odd{"00101123456789"};  // MSIN of 9 digits with a 2-digit MNC
  const PlmnId home{"001", "01"};
  const Suci null = conceal(odd, home);
  // Digit 1 in the low half octet, 0xF after an odd last digit: TS 24.501 figure 9.11.3.4.3a
  EXPECT_EQ(null.output, (Bytes{0x21, 0x43, 0x65, 0x87, 0xF9}));
  EXPECT_EQ(deconceal(null, {}).value(), odd);
  EXPECT_EQ(deconceal(conceal({"310260123456789"}, {"310", "260"}), {}).value().imsi,
            "310260123456789");

  const HomeNetworkKey home_key{7, 1, key(9)};
  HomeNetworkKey other{7, 1, key(9, 1)};
  Suci suci = conceal(odd, home, home_key);
  EXPECT_EQ(suci.output.size(), 5U + 8U);
  EXPECT_EQ(deconceal(suci, std::array{home_key}).value(), odd);
  EXPECT_EQ(deconceal(suci, std::array{other}).error().code, Errc::permission_denied);
  EXPECT_EQ(deconceal(suci, {}).error().code, Errc::not_found);
  other.scheme = 2;
  EXPECT_EQ(deconceal(suci, std::array{other}).error().code, Errc::not_found);
  suci.output.resize(7);
  EXPECT_EQ(deconceal(suci, std::array{home_key}).error().code, Errc::parse_error);

  Suci bad = null;
  bad.output = {0x2A};
  EXPECT_EQ(deconceal(bad, {}).error().code, Errc::parse_error);
  bad.output = {0xF1, 0x32};
  EXPECT_EQ(deconceal(bad, {}).error().code, Errc::parse_error);
  bad.output.clear();
  EXPECT_EQ(deconceal(bad, {}).error().code, Errc::parse_error);
  fake_security().deconceal.fail(Errc::internal);
  EXPECT_EQ(deconceal(null, {}).error().code, Errc::internal);
  EXPECT_EQ(fake_security().deconcealed.size(), 11U);
}

}  // namespace
}  // namespace gstack::core::fakes
