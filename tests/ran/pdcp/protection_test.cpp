// The algorithms of the standard's own vectors, inside a PDCP PDU. Vectors: see
// tests/common/crypto/standard_vectors.h. tests/ran/pdcp/openssl compares whole PDUs.

#include "ran/pdcp/protection.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "tests/common/crypto/packet_stream.h"
#include "tests/common/crypto/standard_vectors.h"

namespace gstack::ran::pdcp {
namespace {

using crypto::test::CipherVector;
using crypto::test::from_hex;
using crypto::test::MacVector;
using Bytes = std::vector<uint8_t>;

std::array<uint8_t, 16> key_of(const char* hex) {
  std::array<uint8_t, 16> key{};
  const Bytes bytes = from_hex(hex);
  std::copy(bytes.begin(), bytes.end(), key.begin());
  return key;
}

SecurityConfig cipher_only(NeaId nea, const char* key) {
  SecurityConfig config{};
  config.nea = nea;
  config.cipher = true;
  config.k_enc = key_of(key);
  return config;
}

SecurityConfig integrity_only(NiaId nia, const char* key) {
  SecurityConfig config{};
  config.nia = nia;
  config.integrity = true;
  config.k_int = key_of(key);
  return config;
}

// The whole octets of a vector; its last bits, if they do not fill one, are left out.
void check_cipher(NeaId nea, const CipherVector& vector) {
  const Bytes plain = from_hex(vector.plaintext), ciphered = from_hex(vector.ciphertext);
  const size_t octets = vector.bits / 8;
  for (const uint8_t clear : {uint8_t{2}, uint8_t{3}, uint8_t{4}}) {
    const Protection keys(
        cipher_only(nea, vector.key),
        {.bearer = vector.bearer, .direction = vector.dir, .clear_bytes = clear, .srb = false});
    EXPECT_EQ(keys.mac_bytes(), 0U);
    Bytes pdu(clear, 0x5A);
    pdu.insert(pdu.end(), plain.begin(), plain.begin() + static_cast<ptrdiff_t>(octets));
    const PduJob job{.count = vector.count, .pdu = pdu};
    keys.protect({&job, 1});
    EXPECT_TRUE(std::all_of(pdu.begin(), pdu.begin() + clear, [](uint8_t b) { return b == 0x5A; }));
    EXPECT_TRUE(std::equal(pdu.begin() + clear, pdu.end(), ciphered.begin()));
  }
}

TEST(PdcpProtection, CiphersAsTheStandardVectors) {
  size_t uplink = 0, downlink = 0;
  for (const CipherVector& vector : crypto::test::uea2_vectors()) {
    check_cipher(NeaId::Nea1, vector);
    ++(vector.dir == 0 ? uplink : downlink);
  }
  for (const CipherVector& vector : crypto::test::eea2_vectors()) {
    check_cipher(NeaId::Nea2, vector);
    ++(vector.dir == 0 ? uplink : downlink);
  }
  EXPECT_GE(uplink, 2U);
  EXPECT_GE(downlink, 2U);
}

void flip(Bytes& pdu, size_t bit) {
  pdu.at(bit / 8) = static_cast<uint8_t>(pdu.at(bit / 8) ^ 0x80 >> (bit % 8));
}

// The message of a vector stands for PDCP header, SDAP header and data: all of it is protected.
void check_integrity(NiaId nia, const MacVector& vector, size_t& checked) {
  if (vector.bits % 8 != 0) {
    return;
  }
  ++checked;
  const Protection keys(
      integrity_only(nia, vector.key),
      {.bearer = vector.bearer, .direction = vector.dir, .clear_bytes = 4, .srb = false});
  const Bytes message = from_hex(vector.message);
  Bytes pdu = message;
  pdu.resize(message.size() + 4);
  const PduJob job{.count = vector.count, .pdu = pdu};
  keys.protect({&job, 1});
  EXPECT_TRUE(std::equal(message.begin(), message.end(), pdu.begin()));
  const std::span<const uint8_t> mac = std::span<const uint8_t>(pdu).last(4);
  EXPECT_EQ(uint32_t{mac[0]} << 24 | uint32_t{mac[1]} << 16 | uint32_t{mac[2]} << 8 | mac[3],
            vector.mac);
  EXPECT_TRUE(keys.verify(job));
  // Every bit counts, in the headers as in the data and in the MAC-I.
  for (size_t bit = 0; bit < std::min<size_t>(pdu.size() * 8, 400); ++bit) {
    flip(pdu, bit);
    EXPECT_FALSE(keys.verify(job)) << "bit " << bit;
    flip(pdu, bit);
  }
  for (size_t bit = message.size() * 8; bit < pdu.size() * 8; ++bit) {
    flip(pdu, bit);
    EXPECT_FALSE(keys.verify(job)) << "bit " << bit;
    flip(pdu, bit);
  }
}

TEST(PdcpProtection, ProtectsAsTheStandardVectors) {
  size_t nia1 = 0, nia2 = 0;
  for (const MacVector& vector : crypto::test::eia1_vectors()) {
    check_integrity(NiaId::Nia1, vector, nia1);
  }
  for (const MacVector& vector : crypto::test::eia2_vectors()) {
    check_integrity(NiaId::Nia2, vector, nia2);
  }
  EXPECT_GE(nia1, 3U);
  EXPECT_GE(nia2, 3U);
}

// TS 38.323 V17.5.0 5.8: the MAC-I is ciphered with the data, the headers are not.
TEST(PdcpProtection, TheMacIIsCiphered) {
  const Channel channel{.bearer = 4, .direction = 1, .clear_bytes = 4, .srb = false};
  SecurityConfig config = integrity_only(NiaId::Nia2, "2bd6459f82c5b300952c49104881ff48");
  const Protection plain_keys(config, channel);
  config.nea = NeaId::Nea2;
  config.cipher = true;
  config.k_enc = key_of("d3c5d592327fb11c4035c6680af8c6d1");
  const Protection keys(config, channel);
  Bytes integrity_only_pdu(40, 0x11), pdu(40, 0x11), keystream(40, 0);
  const PduJob plain{.count = 77, .pdu = integrity_only_pdu}, both{.count = 77, .pdu = pdu},
      zeros{.count = 77, .pdu = keystream};
  plain_keys.protect({&plain, 1});
  keys.protect({&both, 1});
  keys.crypt({&zeros, 1});
  EXPECT_NE(Bytes(keystream.end() - 4, keystream.end()), Bytes(4, 0));
  for (size_t i = 0; i < pdu.size(); ++i) {
    EXPECT_EQ(pdu[i], integrity_only_pdu[i] ^ keystream[i]) << i;
    EXPECT_EQ(keystream[i] == 0 || i >= 4, true) << "a clear byte was ciphered: " << i;
  }
  EXPECT_FALSE(keys.verify(both));
  keys.crypt({&both, 1});
  EXPECT_TRUE(keys.verify(both));
}

// Four at a time, with a rest, give what one at a time gives.
TEST(PdcpProtection, BatchesEqualSinglePdus) {
  const Channel channel{.bearer = 9, .direction = 0, .clear_bytes = 3, .srb = false};
  for (const NiaId nia : {NiaId::Nia1, NiaId::Nia2}) {
    SecurityConfig config = integrity_only(nia, "2bd6459f82c5b300952c49104881ff48");
    config.nea = NeaId::Nea1;
    config.cipher = true;
    config.k_enc = key_of("d3c5d592327fb11c4035c6680af8c6d1");
    const Protection keys(config, channel);
    for (size_t n = 1; n <= 9; ++n) {
      std::vector<Bytes> batch, single;
      std::vector<PduJob> jobs;
      for (size_t i = 0; i < n; ++i) {
        batch.emplace_back(8 + 37 * i, static_cast<uint8_t>(i));
      }
      single = batch;
      for (size_t i = 0; i < n; ++i) {
        const auto count = static_cast<uint32_t>(1000 * i);
        jobs.push_back({.count = count, .pdu = batch[i]});
        const PduJob job{.count = count, .pdu = single[i]};
        keys.protect({&job, 1});
      }
      keys.protect(jobs);
      EXPECT_EQ(batch, single) << n;
    }
  }
}

// TS 38.323 6.3.4: an SRB has a MAC-I of zeros while integrity protection is not configured.
TEST(PdcpProtection, AnSrbWithoutSecurityHasAMacIOfZeros) {
  const Protection keys(SecurityConfig{},
                        {.bearer = 0, .direction = 1, .clear_bytes = 2, .srb = true});
  EXPECT_EQ(keys.mac_bytes(), 4U);
  EXPECT_FALSE(keys.checks_integrity());
  Bytes pdu = {0x00, 0x01, 0xAA, 0xBB, 0xFF, 0xFF, 0xFF, 0xFF};
  const PduJob job{.count = 1, .pdu = pdu};
  keys.protect({&job, 1});
  EXPECT_EQ(pdu, (Bytes{0x00, 0x01, 0xAA, 0xBB, 0, 0, 0, 0}));
  pdu.back() = 1;
  EXPECT_TRUE(keys.verify(job));
}

// TS 33.501 V17.16.0 D.1: the receiver does not check the MAC-I of NIA0.
TEST(PdcpProtection, Nia0IsNotChecked) {
  const Protection keys(integrity_only(NiaId::Nia0, "2bd6459f82c5b300952c49104881ff48"),
                        {.bearer = 0, .direction = 0, .clear_bytes = 2, .srb = true});
  Bytes pdu = {0x00, 0x01, 0xAA, 0xBB, 1, 2, 3, 4};
  const PduJob job{.count = 1, .pdu = pdu};
  EXPECT_TRUE(keys.verify(job));
  keys.protect({&job, 1});
  EXPECT_EQ(pdu, (Bytes{0x00, 0x01, 0xAA, 0xBB, 0, 0, 0, 0}));
}

TEST(PdcpProtectionDeathTest, ConfigurationsThatDoNotExist) {
  const Channel drb{.bearer = 0, .direction = 0, .clear_bytes = 3, .srb = false};
  const Channel srb{.bearer = 0, .direction = 0, .clear_bytes = 2, .srb = true};
  const char* const key = "2bd6459f82c5b300952c49104881ff48";
  EXPECT_DEATH(Protection(cipher_only(NeaId::Nea3, key), drb), "no such ciphering algorithm");
  EXPECT_DEATH(Protection(integrity_only(NiaId::Nia3, key), drb), "no such integrity algorithm");
  EXPECT_DEATH(Protection(integrity_only(NiaId::Nia0, key), drb), "Nia0");
  EXPECT_DEATH(Protection(cipher_only(NeaId::Nea2, key), srb), "integrity");
}

// ran-protocols.md 9.5: the newest command whose barrier comes wins, and older ones are void.
TEST(PdcpPendingKeys, OlderCommandsGoWithTheNewerOne) {
  const Channel channel{.bearer = 0, .direction = 0, .clear_bytes = 3, .srb = false};
  const auto keys = [&](const char* key) {
    return Protection(integrity_only(NiaId::Nia2, key), channel);
  };
  Bytes pdu(20, 7);
  const PduJob job{.count = 5, .pdu = pdu};
  const Protection a = keys("2bd6459f82c5b300952c49104881ff48");
  const Protection b = keys("d3c5d592327fb11c4035c6680af8c6d1");
  b.protect({&job, 1});

  PendingKeys pending;
  EXPECT_TRUE(pending.empty());
  EXPECT_FALSE(pending.take(2));
  pending.add(0xFFFF, a);
  pending.add(0, b);
  EXPECT_FALSE(pending.empty());
  EXPECT_DEATH(pending.add(1, a), "third");
  EXPECT_FALSE(pending.take(1));
  std::optional<Protection> taken = pending.take(0);
  ASSERT_TRUE(taken);
  EXPECT_TRUE(taken->verify(job));
  EXPECT_TRUE(pending.empty());
  EXPECT_FALSE(pending.take(0xFFFF));

  pending.add(3, a);
  pending.add(4, b);
  taken = pending.take(3);
  ASSERT_TRUE(taken);
  EXPECT_FALSE(taken->verify(job));
  EXPECT_FALSE(pending.empty());
  taken = pending.take(4);
  ASSERT_TRUE(taken);
  EXPECT_TRUE(taken->verify(job));
  EXPECT_TRUE(pending.empty());

  pending.add(5, a);
  EXPECT_DEATH(pending.add(5, b), "epochs go up");
}

}  // namespace
}  // namespace gstack::ran::pdcp
