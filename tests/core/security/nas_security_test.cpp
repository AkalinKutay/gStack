#include <gtest/gtest.h>

#include "common/crypto/cipher.h"
#include "common/crypto/integrity.h"
#include "tests/core/security/reference.h"

namespace gstack::core {
namespace {

using test::fixed;
using test::from_hex;
using test::last;
using test::operator+;
using test::to_bytes;

constexpr uint32_t kLastCount = 0xFFFFFF;  // 24 bits: TS 24.501 V17.18.1 4.4.3.1

// AUTHENTICATION RESPONSE header and some octets
const Bytes kMessage = {0x7E, 0x00, 0x57, 0x2D, 0x10, 0x01, 0x02, 0x03, 0x04, 0x05,
                        0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F};

Bytes octets(uint32_t value) {
  return {static_cast<uint8_t>(value >> 24), static_cast<uint8_t>(value >> 16),
          static_cast<uint8_t>(value >> 8), static_cast<uint8_t>(value)};
}

// The NAS security of the other side, from the standard and not from the module: keys as in
// key_hierarchy_test.cpp, NEA2 and NIA2 by OpenSSL. NEA1 and NIA1 come from common/crypto, which
// has the test data for them.
class Peer {
 public:
  Peer(const Bytes& kamf, IntegrityAlg integrity, CipherAlg ciphering)
      : integrity_(integrity),
        ciphering_(ciphering),
        integrity_key_(last(
            test::hmac_sha256(kamf, from_hex("69020001") + Bytes{static_cast<uint8_t>(integrity)} +
                                        from_hex("0001")),
            16)),
        ciphering_key_(last(
            test::hmac_sha256(kamf, from_hex("69010001") + Bytes{static_cast<uint8_t>(ciphering)} +
                                        from_hex("0001")),
            16)) {}

  // Its own inverse.
  Bytes cipher(uint32_t count, bool downlink, Bytes data) const {
    switch (ciphering_) {
      case CipherAlg::nea0:
        break;
      case CipherAlg::nea1:
        crypto::Nea1(fixed<Key128>(ciphering_key_)).crypt(count, 1, downlink ? 1 : 0, data);
        break;
      case CipherAlg::nea2:  // TS 33.401 V17.7.0 B.1.3
        return test::aes128_ctr(ciphering_key_, block(count, downlink) + Bytes(8, 0), data);
    }
    return data;
  }

  // Covers the sequence number and the message (TS 24.501 4.4.3.3).
  Bytes mac(uint32_t count, bool downlink, const Bytes& covered) const {
    switch (integrity_) {
      case IntegrityAlg::nia0:
        break;
      case IntegrityAlg::nia1:
        return octets(
            crypto::Nia1(fixed<Key128>(integrity_key_)).mac(count, 1, downlink ? 1 : 0, covered));
      case IntegrityAlg::nia2: {  // TS 33.401 B.2.3
        const Bytes mac = test::aes128_cmac(integrity_key_, block(count, downlink) + covered);
        return {mac.begin(), mac.begin() + 4};
      }
    }
    return Bytes(4, 0);
  }

  Bytes protect(const Bytes& plain, SecurityHeader header, uint32_t count,
                bool downlink = false) const {
    const bool ciphered = header == SecurityHeader::integrity_ciphered ||
                          header == SecurityHeader::integrity_ciphered_new_context;
    const Bytes covered =
        Bytes{static_cast<uint8_t>(count)} + (ciphered ? cipher(count, downlink, plain) : plain);
    return Bytes{0x7E, static_cast<uint8_t>(header)} + mac(count, downlink, covered) + covered;
  }

 private:
  // COUNT, BEARER = 1 (5 bits), DIRECTION, 26 zeros
  static Bytes block(uint32_t count, bool downlink) {
    return octets(count) + Bytes{static_cast<uint8_t>(downlink ? 0x0C : 0x08), 0, 0, 0};
  }

  IntegrityAlg integrity_;
  CipherAlg ciphering_;
  Bytes integrity_key_, ciphering_key_;
};

NasPduBuffer buffer(const Bytes& message) { return {Bytes(NasPduBuffer::kHeadroom) + message}; }

struct Algorithms {
  IntegrityAlg integrity;
  CipherAlg ciphering;
};

class NasSecurity : public testing::Test {
 protected:
  static Key256 kamf() { return fixed<Key256>(kKamf); }
  static NasSecurityContext context(Algorithms algorithms = {IntegrityAlg::nia2, CipherAlg::nea2}) {
    return {2, kamf(), algorithms.integrity, algorithms.ciphering};
  }
  static Peer peer(Algorithms algorithms = {IntegrityAlg::nia2, CipherAlg::nea2}) {
    return {kKamf, algorithms.integrity, algorithms.ciphering};
  }
  static bool accepted(NasSecurityContext& amf, Bytes pdu) {
    const Result<UnprotectedNas> received = amf.unprotect(pdu);
    EXPECT_TRUE(received);
    return received && received.value().integrity_verified;
  }

  static inline const Bytes kKamf =
      from_hex("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f");
};

class NasAlgorithms : public NasSecurity, public testing::WithParamInterface<Algorithms> {};
INSTANTIATE_TEST_SUITE_P(All, NasAlgorithms,
                         testing::Values(Algorithms{IntegrityAlg::nia0, CipherAlg::nea0},
                                         Algorithms{IntegrityAlg::nia1, CipherAlg::nea0},
                                         Algorithms{IntegrityAlg::nia1, CipherAlg::nea1},
                                         Algorithms{IntegrityAlg::nia2, CipherAlg::nea0},
                                         Algorithms{IntegrityAlg::nia2, CipherAlg::nea1},
                                         Algorithms{IntegrityAlg::nia1, CipherAlg::nea2},
                                         Algorithms{IntegrityAlg::nia2, CipherAlg::nea2}),
                         [](const auto& tested) {
                           return "Nia" + std::to_string(static_cast<int>(tested.param.integrity)) +
                                  "Nea" + std::to_string(static_cast<int>(tested.param.ciphering));
                         });

TEST_P(NasAlgorithms, DownlinkIsWhatTheStandardSays) {
  NasSecurityContext amf = context(GetParam());
  const Peer ue = peer(GetParam());
  EXPECT_EQ(amf.integrity(), GetParam().integrity);
  EXPECT_EQ(amf.ciphering(), GetParam().ciphering);
  EXPECT_EQ(amf.ngksi(), 2);
  // Beyond the first overflow of the sequence number
  for (uint32_t count = 0; count < 260; ++count) {
    const SecurityHeader header = count == 0  ? SecurityHeader::integrity_new_context
                                  : count % 2 ? SecurityHeader::integrity_ciphered
                                              : SecurityHeader::integrity;
    NasPduBuffer message = buffer(kMessage);
    const Result<BytesView> sent = amf.protect(message, header);
    ASSERT_TRUE(sent);
    ASSERT_EQ(sent.value().data(), message.data.data());
    ASSERT_EQ(to_bytes(sent.value()), ue.protect(kMessage, header, count, true)) << count;
  }
}

TEST_P(NasAlgorithms, UplinkIsVerifiedAndDeciphered) {
  NasSecurityContext amf = context(GetParam());
  const Peer ue = peer(GetParam());
  for (uint32_t count = 0; count < 600; ++count) {
    if (count % 7 == 3) {
      continue;  // lost on the way
    }
    const SecurityHeader header = count == 0  ? SecurityHeader::integrity_ciphered_new_context
                                  : count % 2 ? SecurityHeader::integrity_ciphered
                                              : SecurityHeader::integrity;
    Bytes pdu = ue.protect(kMessage, header, count);
    const Result<UnprotectedNas> received = amf.unprotect(pdu);
    ASSERT_TRUE(received);
    ASSERT_TRUE(received.value().integrity_verified) << count;
    EXPECT_EQ(received.value().header, header);
    EXPECT_EQ(received.value().ul_count, count);
    EXPECT_EQ(received.value().plain.data(), pdu.data() + 7);
    ASSERT_EQ(to_bytes(received.value().plain), kMessage) << count;
    EXPECT_EQ(amf.last_ul_count(), count);
  }
  EXPECT_FALSE(amf.needs_rekey());
}

TEST_P(NasAlgorithms, ContainerOfAnInitialMessage) {
  const NasSecurityContext amf = context(GetParam());
  const Peer ue = peer(GetParam());
  for (const uint32_t count : {0U, 1U, 0x1234U, kLastCount}) {
    EXPECT_EQ(amf.decipher_container(ue.cipher(count, false, kMessage), count), kMessage);
  }
  EXPECT_TRUE(amf.decipher_container({}, 0).empty());
}

TEST_F(NasSecurity, EveryChangedOctetFailsTheMac) {
  for (const Algorithms algorithms : {Algorithms{IntegrityAlg::nia1, CipherAlg::nea1},
                                      Algorithms{IntegrityAlg::nia2, CipherAlg::nea2}}) {
    NasSecurityContext amf = context(algorithms);
    const Bytes good = peer(algorithms).protect(kMessage, SecurityHeader::integrity_ciphered, 5);
    for (size_t i = 2; i < good.size(); ++i) {
      Bytes changed = good;
      changed[i] ^= 0x80;
      const Bytes sent = changed;
      const Result<UnprotectedNas> received = amf.unprotect(changed);
      ASSERT_TRUE(received);
      EXPECT_FALSE(received.value().integrity_verified) << "octet " << i;
      EXPECT_EQ(received.value().ul_count, 0U);
      EXPECT_EQ(changed, sent) << "still ciphered";
      EXPECT_EQ(received.value().plain.data(), changed.data() + 7);
    }
    EXPECT_EQ(amf.last_ul_count(), 0U);
    EXPECT_TRUE(accepted(amf, good)) << "the failures did not move the COUNT";
    EXPECT_EQ(amf.last_ul_count(), 5U);
  }
}

TEST_F(NasSecurity, OtherKeysAndDirectionsFailTheMac) {
  NasSecurityContext amf = context();
  Bytes other_kamf = kKamf;
  other_kamf[31] ^= 1;
  const Peer stranger(other_kamf, IntegrityAlg::nia2, CipherAlg::nea2);
  EXPECT_FALSE(accepted(amf, stranger.protect(kMessage, SecurityHeader::integrity, 0)));
  // A downlink message sent back to the network: same key and COUNT, other DIRECTION
  EXPECT_FALSE(accepted(amf, peer().protect(kMessage, SecurityHeader::integrity, 0, true)));
  EXPECT_TRUE(accepted(amf, peer().protect(kMessage, SecurityHeader::integrity, 0)));
}

// TS 24.501 4.4.3.2: a NAS COUNT is accepted at most once.
TEST_F(NasSecurity, ReplaysAreRefused) {
  const Peer ue = peer();
  NasSecurityContext amf = context();
  const auto message = [&](uint32_t count) {
    return ue.protect(kMessage, SecurityHeader::integrity_ciphered, count);
  };
  EXPECT_TRUE(accepted(amf, message(0)));
  EXPECT_FALSE(accepted(amf, message(0)));
  EXPECT_TRUE(accepted(amf, message(3)));
  for (uint32_t count = 0; count <= 3; ++count) {
    EXPECT_FALSE(accepted(amf, message(count))) << count;
  }
  EXPECT_EQ(amf.last_ul_count(), 3U);
  // 256 later the sequence number is the same, but not the COUNT.
  EXPECT_TRUE(accepted(amf, message(259)));
  EXPECT_FALSE(accepted(amf, message(3)));
  EXPECT_FALSE(accepted(amf, message(259)));
  EXPECT_EQ(amf.last_ul_count(), 259U);
}

TEST_F(NasSecurity, UplinkCountIsEstimatedUpTo256Ahead) {
  const Peer ue = peer();
  const auto message = [&](uint32_t count) {
    return ue.protect(kMessage, SecurityHeader::integrity, count);
  };
  for (const uint32_t first : {0U, 1U, 0x7FU, 0xFEU, 0xFFU}) {
    {
      NasSecurityContext amf = context();
      ASSERT_TRUE(accepted(amf, message(first)));
      EXPECT_FALSE(accepted(amf, message(first + 257)));
      EXPECT_TRUE(accepted(amf, message(first + 256))) << first;
      EXPECT_EQ(amf.last_ul_count(), first + 256);
    }
    {
      NasSecurityContext amf = context();
      ASSERT_TRUE(accepted(amf, message(first)));
      EXPECT_TRUE(accepted(amf, message(first + 1))) << first;
    }
  }
}

// TS 24.501 4.4.3.5
TEST_F(NasSecurity, UplinkCountDoesNotWrap) {
  const Peer ue = peer();
  NasSecurityContext amf = context();
  const auto message = [&](uint32_t count) {
    return ue.protect(kMessage, SecurityHeader::integrity, count);
  };
  uint32_t rekey_at = 0;
  for (uint32_t count = 0xFF; count <= kLastCount; count += 0x100) {
    ASSERT_TRUE(accepted(amf, message(count))) << count;
    if (rekey_at == 0 && amf.needs_rekey()) {
      rekey_at = count;
    }
  }
  EXPECT_EQ(amf.last_ul_count(), kLastCount);
  // Early enough for a new AKA, but not in the first 99 % of the life of the key
  EXPECT_GT(rekey_at, kLastCount - kLastCount / 100);
  EXPECT_LT(rekey_at, kLastCount - 0x100);
  // The COUNT of the next message would be 0 or have 25 bits.
  for (const uint32_t count : {0U, 5U, kLastCount, kLastCount + 1, kLastCount + 6}) {
    EXPECT_FALSE(accepted(amf, message(count))) << count;
  }
  EXPECT_EQ(amf.last_ul_count(), kLastCount);
  EXPECT_TRUE(amf.needs_rekey());
}

// Protects a message with each COUNT from 0 to the last but one. Returns the first one after which
// a new key is needed, 0 for none.
uint32_t use_downlink_counts(NasSecurityContext& amf, const Bytes& message) {
  NasPduBuffer used = buffer(message);
  uint32_t rekey_at = 0;
  for (uint32_t count = 0; count < kLastCount; ++count) {
    std::fill_n(used.data.begin(), NasPduBuffer::kHeadroom, uint8_t{0});
    if (!amf.protect(used, SecurityHeader::integrity)) {
      ADD_FAILURE() << count;
      break;
    }
    if (rekey_at == 0 && amf.needs_rekey()) {
      rekey_at = count;
    }
  }
  return rekey_at;
}

TEST_F(NasSecurity, DownlinkCountDoesNotWrap) {
  const Algorithms algorithms{IntegrityAlg::nia2, CipherAlg::nea0};
  NasSecurityContext amf = context(algorithms);
  const Bytes message = {0x7E, 0x00, 0x68};
  const uint32_t rekey_at = use_downlink_counts(amf, message);
  EXPECT_GT(rekey_at, kLastCount - kLastCount / 100);
  EXPECT_LT(rekey_at, kLastCount - 0x100);

  NasPduBuffer final = buffer(message);
  const Result<BytesView> sent = amf.protect(final, SecurityHeader::integrity);
  ASSERT_TRUE(sent);
  EXPECT_EQ(to_bytes(sent.value()),
            peer(algorithms).protect(message, SecurityHeader::integrity, kLastCount, true));

  for (int i = 0; i < 2; ++i) {
    NasPduBuffer over = buffer(message);
    const Result<BytesView> refused = amf.protect(over, SecurityHeader::integrity);
    ASSERT_FALSE(refused);
    EXPECT_EQ(refused.error().code, Errc::out_of_range);
    EXPECT_EQ(over.data, buffer(message).data);
  }
}

// TS 24.501 4.4.3.2 and 4.4.3.5, TS 33.501 V17.16.0 D.1: no check of the MAC, no replay protection,
// the counts wrap and no new AKA is started.
TEST_F(NasSecurity, NullIntegrityUplink) {
  const Algorithms null{IntegrityAlg::nia0, CipherAlg::nea0};
  NasSecurityContext amf = context(null);
  const Peer ue = peer(null);
  Bytes uplink = ue.protect(kMessage, SecurityHeader::integrity, 0);
  uplink[2] = 0xFF;
  EXPECT_TRUE(accepted(amf, uplink));
  EXPECT_TRUE(accepted(amf, uplink));
  for (uint32_t count = amf.last_ul_count() + 0xFF; count <= kLastCount; count += 0x100) {
    ASSERT_TRUE(accepted(amf, ue.protect(kMessage, SecurityHeader::integrity, count)));
    ASSERT_FALSE(amf.needs_rekey()) << count;
  }
  EXPECT_EQ(amf.last_ul_count(), kLastCount);
  EXPECT_TRUE(accepted(amf, ue.protect(kMessage, SecurityHeader::integrity, 1)));
  EXPECT_EQ(amf.last_ul_count(), 1U);
}

// The sequence number of the next message is lower, and the overflow counter is at its end.
TEST_F(NasSecurity, NullIntegrityUplinkWrapsBetweenTwoMessages) {
  const Algorithms ciphered{IntegrityAlg::nia0, CipherAlg::nea2};
  NasSecurityContext amf = context(ciphered);
  const Peer ue = peer(ciphered);
  constexpr uint32_t kBeforeWrap = 0xFFFFF0;
  for (uint32_t count = 0xF0; count <= kBeforeWrap; count += 0x100) {
    ASSERT_TRUE(accepted(amf, ue.protect(kMessage, SecurityHeader::integrity, count)));
  }
  ASSERT_EQ(amf.last_ul_count(), kBeforeWrap);
  Bytes pdu = ue.protect(kMessage, SecurityHeader::integrity_ciphered, 1);
  const Result<UnprotectedNas> received = amf.unprotect(pdu);
  ASSERT_TRUE(received);
  EXPECT_EQ(received.value().ul_count, 1U);
  EXPECT_EQ(to_bytes(received.value().plain), kMessage) << "deciphered with COUNT 1";
  EXPECT_EQ(amf.last_ul_count(), 1U);
}

TEST_F(NasSecurity, NullIntegrityDownlink) {
  const Algorithms null{IntegrityAlg::nia0, CipherAlg::nea0};
  NasSecurityContext amf = context(null);
  const Bytes message = {0x7E, 0x00, 0x68};
  EXPECT_EQ(use_downlink_counts(amf, message), 0U);
  for (const uint32_t count : {kLastCount, 0U, 1U}) {
    NasPduBuffer next = buffer(message);
    const Result<BytesView> sent = amf.protect(next, SecurityHeader::integrity);
    ASSERT_TRUE(sent) << count;
    EXPECT_EQ(to_bytes(sent.value()),
              peer(null).protect(message, SecurityHeader::integrity, count, true));
  }
}

TEST_F(NasSecurity, Kgnb) {
  const NasSecurityContext amf = context();
  // FC 0x6E, UL NAS COUNT, 3GPP access: TS 33.501 A.9
  EXPECT_EQ(to_bytes(amf.derive_kgnb(0).bytes()),
            test::hmac_sha256(kKamf, from_hex("6e000000000004010001")));
  EXPECT_EQ(to_bytes(amf.derive_kgnb(0x00ABCDEF).bytes()),
            test::hmac_sha256(kKamf, from_hex("6e00abcdef0004010001")));
}

TEST_F(NasSecurity, HeadersOpenWithoutAContext) {
  const Peer ue = peer();
  for (const SecurityHeader header :
       {SecurityHeader::integrity, SecurityHeader::integrity_ciphered,
        SecurityHeader::integrity_new_context, SecurityHeader::integrity_ciphered_new_context}) {
    Bytes pdu = ue.protect(kMessage, header, 9);
    const Bytes sent = pdu;
    const Result<UnprotectedNas> opened = open_unverified(pdu);
    ASSERT_TRUE(opened);
    EXPECT_EQ(opened.value().header, header);
    EXPECT_FALSE(opened.value().integrity_verified);
    EXPECT_EQ(opened.value().ul_count, 0U);
    EXPECT_EQ(opened.value().plain.data(), pdu.data() + 7);
    EXPECT_EQ(opened.value().plain.size(), kMessage.size());
    EXPECT_EQ(pdu, sent);
    NasSecurityContext amf = context();
    EXPECT_TRUE(accepted(amf, pdu)) << "unprotect() can follow";
  }
}

TEST_F(NasSecurity, PlainMessages) {
  NasSecurityContext amf = context();
  Bytes pdu = kMessage;
  for (const Result<UnprotectedNas>& opened : {open_unverified(pdu), amf.unprotect(pdu)}) {
    ASSERT_TRUE(opened);
    EXPECT_EQ(opened.value().header, SecurityHeader::plain);
    EXPECT_FALSE(opened.value().integrity_verified);
    EXPECT_EQ(opened.value().plain.data(), pdu.data());
    EXPECT_EQ(to_bytes(opened.value().plain), kMessage);
  }
  EXPECT_TRUE(accepted(amf, peer().protect(kMessage, SecurityHeader::integrity, 0)));
}

TEST_F(NasSecurity, MalformedMessages) {
  NasSecurityContext amf = context();
  std::vector<Bytes> malformed = {
      {},
      {0x7E},
      {0x7E, 0x00},
      {0x2E, 0x01, 0x01, 0xC1},                       // 5GSM: TS 24.007 V17.5.0 11.2.3.1.1A
      {0x7E, 0x05, 0, 0, 0, 0, 0, 0x7E, 0x00, 0x57},  // reserved: table 9.3.1
      {0x7E, 0x0F, 0, 0, 0, 0, 0, 0x7E, 0x00, 0x57},
      {0x7E, 0x02, 0, 0, 0, 0, 0, 0x7E, 0x00}};  // a plain message has 3 octets
  for (Bytes& pdu : malformed) {
    for (const Result<UnprotectedNas>& opened : {open_unverified(pdu), amf.unprotect(pdu)}) {
      ASSERT_FALSE(opened);
      EXPECT_EQ(opened.error().code, Errc::parse_error);
    }
  }
}

TEST_F(NasSecurity, SpareHalfOctetIsIgnored) {
  NasSecurityContext amf = context();
  Bytes pdu = peer().protect(kMessage, SecurityHeader::integrity_ciphered, 0);
  pdu[1] |= 0xF0;
  EXPECT_TRUE(accepted(amf, pdu));
}

TEST_F(NasSecurity, ABufferIsProtectedOnce) {
  NasSecurityContext amf = context();
  const Peer ue = peer();
  NasPduBuffer first = buffer(kMessage);
  ASSERT_TRUE(amf.protect(first, SecurityHeader::integrity_ciphered));
  EXPECT_DEATH((void)amf.protect(first, SecurityHeader::integrity_ciphered), "protected before");
  // The retransmission is built again and has the next COUNT.
  NasPduBuffer second = buffer(kMessage);
  const Result<BytesView> sent = amf.protect(second, SecurityHeader::integrity_ciphered);
  EXPECT_EQ(to_bytes(sent.value()),
            ue.protect(kMessage, SecurityHeader::integrity_ciphered, 1, true));
}

TEST_F(NasSecurity, MisuseAborts) {
  NasSecurityContext amf = context();
  NasPduBuffer message = buffer(kMessage);
  NasPduBuffer empty;
  EXPECT_DEATH((void)amf.protect(message, SecurityHeader::plain), "plain message");
  EXPECT_DEATH((void)amf.protect(message, SecurityHeader::integrity_ciphered_new_context),
               "SECURITY MODE COMPLETE");
  EXPECT_DEATH((void)amf.protect(empty, SecurityHeader::integrity), "headroom");
}

TEST_F(NasSecurity, ContextsMove) {
  const Peer ue = peer();
  NasSecurityContext first = context();
  ASSERT_TRUE(accepted(first, ue.protect(kMessage, SecurityHeader::integrity, 0)));
  NasSecurityContext second = std::move(first);
  EXPECT_FALSE(accepted(second, ue.protect(kMessage, SecurityHeader::integrity, 0)));
  EXPECT_TRUE(accepted(second, ue.protect(kMessage, SecurityHeader::integrity, 1)));
  // NOLINTBEGIN(bugprone-use-after-move): the point of the test
  Bytes pdu = ue.protect(kMessage, SecurityHeader::integrity, 2);
  EXPECT_DEATH((void)first.unprotect(pdu), "moved-from");
  EXPECT_DEATH((void)first.ngksi(), "moved-from");
  first = context();
  EXPECT_TRUE(accepted(first, ue.protect(kMessage, SecurityHeader::integrity, 0)));
  // NOLINTEND(bugprone-use-after-move)
}

}  // namespace
}  // namespace gstack::core
