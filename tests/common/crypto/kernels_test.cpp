// Every path that this CPU runs, against the standards and against each other. The packet tests run
// inside an RtScope: with rt_guard an allocation or a blocking call aborts them.

#include "common/crypto/kernels.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <random>
#include <vector>

#include "common/crypto/cipher.h"
#include "common/crypto/gf256.h"
#include "common/crypto/integrity.h"
#include "common/crypto/modes.h"
#include "common/rt/guard.h"
#include "common/types.h"
#include "tests/common/crypto/packet_stream.h"
#include "tests/common/crypto/standard_vectors.h"
#include "tests/common/rt_guard/require.h"

// For all files of common_crypto_test.
GSTACK_REQUIRE_RT_GUARD();

namespace gstack::crypto {

namespace detail {
void PrintTo(const AesKernels* kernels, std::ostream* out) { *out << kernels->name; }
void PrintTo(const Snow3gKernels* kernels, std::ostream* out) { *out << kernels->name; }
}  // namespace detail

namespace {

using detail::AesKernels;
using detail::Snow3gKernels;
using test::from_hex;
using test::key_from_hex;

constexpr const auto path_name = [](const auto& info) { return std::string(info.param->name); };

class AesPath : public testing::TestWithParam<const AesKernels*> {};
class Snow3gPath : public testing::TestWithParam<const Snow3gKernels*> {};
INSTANTIATE_TEST_SUITE_P(Crypto, AesPath, testing::ValuesIn(detail::runnable_aes_kernels()),
                         path_name);
INSTANTIATE_TEST_SUITE_P(Crypto, Snow3gPath, testing::ValuesIn(detail::runnable_snow3g_kernels()),
                         path_name);

// The vectors leave the unused low bits of the last octet 0.
void clear_unused_bits(std::vector<uint8_t>& bytes, uint32_t bits) {
  if (bits % 8 != 0) {
    bytes.back() = static_cast<uint8_t>(bytes.back() & (0xff00U >> (bits % 8)));
  }
}

// Same content at every alignment, with no spare octet behind the end that ASan would miss.
std::vector<uint8_t> random_bytes(std::mt19937_64& random, size_t size) {
  std::vector<uint8_t> bytes(size);
  std::generate(bytes.begin(), bytes.end(), [&] { return static_cast<uint8_t>(random()); });
  return bytes;
}

void set_unused_bits(std::vector<uint8_t>& octets, uint32_t bits) {
  if (bits % 8 != 0) {
    octets.back() = static_cast<uint8_t>(octets.back() | (0xffU >> (bits % 8)));
  }
}

// Computes a MAC with the message at every offset within a cache line. The bits behind the end of
// the message are not part of it, so setting them must not change the result either.
template <class Mac>
void expect_mac_anywhere(std::vector<uint8_t> message, uint32_t bits, uint32_t expected, Mac mac) {
  for (const bool unused_bits_set : {false, true}) {
    if (unused_bits_set) {
      set_unused_bits(message, bits);
    }
    for (size_t offset = 0; offset < kCacheLine; ++offset) {
      AlignedVector<uint8_t> buffer(offset + message.size());
      std::copy(message.begin(), message.end(), buffer.begin() + static_cast<ptrdiff_t>(offset));
      ASSERT_EQ(mac(buffer.data() + offset), expected)
          << bits << " bits, offset " << offset << ", unused bits " << unused_bits_set;
    }
  }
}

// Examples of SNOW 3G specification v1.1, 5.1 and 5.2.
static_assert(detail::kRijndaelSbox.v[0x2a] == 0xe5);
static_assert(detail::kSqSbox.v[0x2a] == 0xac);

// FIPS 197 (upd1), appendices A.1 and B.
TEST_P(AesPath, Fips197Example) {
  const std::vector<uint8_t> key = from_hex("2b7e151628aed2a6abf7158809cf4f3c");
  std::vector<uint8_t> round_keys(detail::kAesRoundKeysSize);
  GetParam()->expand_key(key.data(), round_keys.data());
  EXPECT_TRUE(std::equal(key.begin(), key.end(), round_keys.begin()));
  EXPECT_EQ(std::vector<uint8_t>(round_keys.begin() + 16, round_keys.begin() + 32),
            from_hex("a0fafe1788542cb123a339392a6c7605"));
  EXPECT_EQ(std::vector<uint8_t>(round_keys.end() - 16, round_keys.end()),
            from_hex("d014f9a8c9ee2589e13f0cc8b6630ca6"));

  std::vector<uint8_t> block = from_hex("3243f6a8885a308d313198a2e0370734");
  GetParam()->encrypt_block(round_keys.data(), block.data(), block.data());
  EXPECT_EQ(block, from_hex("3925841d02dc09fbdc118597196a0b32"));
}

TEST_P(AesPath, Eea2Vectors) {
  ASSERT_EQ(test::eea2_vectors().size(), 6);
  for (const auto& v : test::eea2_vectors()) {
    const Nea2 cipher(key_from_hex(v.key), *GetParam());
    std::vector<uint8_t> data = from_hex(v.plaintext);
    ASSERT_EQ(data.size(), (v.bits + 7) / 8);
    cipher.crypt(v.count, v.bearer, v.dir, data);
    clear_unused_bits(data, v.bits);
    EXPECT_EQ(data, from_hex(v.ciphertext)) << v.bits << " bits";
  }
}

TEST_P(AesPath, Eia2Vectors) {
  ASSERT_EQ(test::eia2_vectors().size(), 8);
  int whole_octets = 0;
  for (const auto& v : test::eia2_vectors()) {
    const Key128 key = key_from_hex(v.key);
    const std::vector<uint8_t> message = from_hex(v.message);
    ASSERT_EQ(message.size(), (v.bits + 7) / 8);
    const detail::CmacKey cmac = detail::make_cmac_key(*GetParam(), key);
    const uint64_t prefix = detail::pack_count(v.count, v.bearer, v.dir);
    expect_mac_anywhere(message, v.bits, v.mac, [&](const uint8_t* m) {
      return GetParam()->cbc_mac(cmac.round_keys.data(),
                                 detail::make_cmac_job(cmac, prefix, m, v.bits));
    });
    if (v.bits % 8 == 0) {
      ++whole_octets;
      EXPECT_EQ(Nia2(key, *GetParam()).mac(v.count, v.bearer, v.dir, message), v.mac);
    }
  }
  EXPECT_EQ(whole_octets, 3);  // sets 2, 5 and 8: note in C.2
}

// The 20 000 packets that openssl_test compares octet by octet, here against its recorded digests.
TEST_P(AesPath, MatchesRecordedOpensslResults) {
  test::PacketStream stream;
  const auto reference = test::openssl_reference();
  ASSERT_EQ(reference.size(), test::PacketStream::kPackets / test::PacketStream::kPacketsPerKey);
  for (size_t group = 0; group < reference.size(); ++group) {
    const Key128 key = stream.next_key();
    const Nea2 cipher(key, *GetParam());
    const Nia2 integrity(key, *GetParam());
    test::Digest nea2;
    test::Digest nia2;
    for (size_t i = 0; i < test::PacketStream::kPacketsPerKey; ++i) {
      auto packet = stream.next_packet();
      uint32_t mac = 0;
      {
        const rt::RtScope scope;
        mac = integrity.mac(packet.count, packet.bearer, packet.dir, packet.data);
        cipher.crypt(packet.count, packet.bearer, packet.dir, packet.data);
      }
      nia2.add(mac);
      nea2.add(packet.data);
    }
    ASSERT_EQ(nea2.value(), reference[group].nea2) << "key " << group;
    ASSERT_EQ(nia2.value(), reference[group].nia2) << "key " << group;
  }
}

// Sizes around every block and batch boundary; mac4() mixes them in one call.
TEST_P(AesPath, Mac4EqualsMac) {
  std::mt19937_64 random(4);
  const Nia2 integrity(key_from_hex("000102030405060708090a0b0c0d0e0f"), *GetParam());
  for (int round = 0; round < 3000; ++round) {
    std::array<std::vector<uint8_t>, 4> messages;
    MacJob jobs[4];
    uint32_t expected[4];
    for (size_t i = 0; i < 4; ++i) {
      messages[i] = random_bytes(random, random() % (round % 2 == 0 ? 72 : 1500));
      jobs[i] = {static_cast<uint32_t>(random()), static_cast<uint8_t>(random() % 32),
                 static_cast<uint8_t>(random() % 2), messages[i]};
      expected[i] = integrity.mac(jobs[i].count, jobs[i].bearer, jobs[i].dir, jobs[i].message);
    }
    uint32_t macs[4] = {};
    {
      const rt::RtScope scope;
      integrity.mac4(jobs, macs);
    }
    ASSERT_TRUE(std::equal(macs, macs + 4, expected)) << "round " << round;
  }
}

// CTR of size n is a prefix of CTR of a longer size, at every alignment, and writes nothing else.
TEST_P(AesPath, CtrSizesAndAlignments) {
  std::mt19937_64 random(5);
  const Nea2 cipher(key_from_hex("000102030405060708090a0b0c0d0e0f"), *GetParam());
  constexpr size_t kMax = 400;
  std::vector<uint8_t> keystream(kMax);
  cipher.crypt(7, 3, 1, keystream);
  for (size_t size = 0; size <= kMax; ++size) {
    const size_t offset = random() % 64;
    std::vector<uint8_t> buffer = random_bytes(random, offset + size + 64);
    std::vector<uint8_t> expected = buffer;
    for (size_t i = 0; i < size; ++i) {
      expected[offset + i] ^= keystream[i];
    }
    cipher.crypt(7, 3, 1, std::span(buffer).subspan(offset, size));
    ASSERT_EQ(buffer, expected) << "size " << size << " offset " << offset;
  }
}

std::vector<uint32_t> keystream_words(const Snow3gKernels& kernels, const char* key_words,
                                      const std::array<uint32_t, 4>& iv, size_t words) {
  // The document prints K0 first, the kernel takes K3 first.
  const std::vector<uint8_t> k = from_hex(key_words);
  std::vector<uint8_t> key;
  for (size_t word = 4; word-- > 0;) {
    key.insert(key.end(), k.begin() + static_cast<ptrdiff_t>(4 * word),
               k.begin() + static_cast<ptrdiff_t>(4 * word + 4));
  }
  std::vector<uint8_t> z(4 * words);
  kernels.xor_keystream(key.data(), iv.data(), z.data(), z.size());
  std::vector<uint32_t> result(words);
  for (size_t i = 0; i < words; ++i) {
    std::memcpy(&result[i], z.data() + 4 * i, 4);
    result[i] = __builtin_bswap32(result[i]);
  }
  return result;
}

// Document 3 (standard_vectors.h), 3.3-3.6. Set 4 uses every entry of every S-box and alpha table.
TEST_P(Snow3gPath, KeystreamVectors) {
  using Words = std::vector<uint32_t>;
  EXPECT_EQ(keystream_words(*GetParam(), "2bd6459f82c5b300952c49104881ff48",
                            {0xea024714, 0xad5c4d84, 0xdf1f9b25, 0x1c0bf45f}, 2),
            (Words{0xabee9704, 0x7ac31373}));
  EXPECT_EQ(keystream_words(*GetParam(), "8ce33e2cc3c0b5fc1f3de8a6dc66b1f3",
                            {0xd3c5d592, 0x327fb11c, 0xde551988, 0xceb2f9b7}, 2),
            (Words{0xeff8a342, 0xf751480f}));
  EXPECT_EQ(keystream_words(*GetParam(), "4035c6680af8c6d1a8ff8667b1714013",
                            {0x62a54098, 0x1ba6f9b7, 0x4592b0e7, 0x8690f71b}, 2),
            (Words{0xa8c874a9, 0x7ae7c4f8}));
  const Words z = keystream_words(*GetParam(), "0ded7263109cf92e3352255a140e0f76",
                                  {0x6b68079a, 0x41a7c4c9, 0x1befd79f, 0x7fdcc233}, 2500);
  EXPECT_EQ(z[0], 0xd712c05c);
  EXPECT_EQ(z[1], 0xa937c2a6);
  EXPECT_EQ(z[2], 0xeb7eaae3);
  EXPECT_EQ(z[2499], 0x9c0db3aa);
}

TEST_P(Snow3gPath, Uea2Vectors) {
  ASSERT_EQ(test::uea2_vectors().size(), 5);
  for (const auto& v : test::uea2_vectors()) {
    const Nea1 cipher(key_from_hex(v.key), *GetParam());
    std::vector<uint8_t> data = from_hex(v.plaintext);
    ASSERT_EQ(data.size(), (v.bits + 7) / 8);
    cipher.crypt(v.count, v.bearer, v.dir, data);
    clear_unused_bits(data, v.bits);
    EXPECT_EQ(data, from_hex(v.ciphertext)) << v.bits << " bits";
  }
}

TEST_P(Snow3gPath, Uia2Vectors) {
  ASSERT_EQ(test::uia2_vectors().size(), 6);
  for (const auto& v : test::uia2_vectors()) {
    const std::vector<uint8_t> message = from_hex(v.message);
    ASSERT_EQ(message.size(), (v.bits + 7) / 8);
    expect_mac_anywhere(message, v.bits, v.mac, [&](const uint8_t* m) {
      return detail::uia2(*GetParam(), key_from_hex(v.key), v.count, v.fresh, v.dir, m, v.bits);
    });
  }
}

TEST_P(Snow3gPath, Eia1Vectors) {
  ASSERT_EQ(test::eia1_vectors().size(), 7);
  int whole_octets = 0;
  for (const auto& v : test::eia1_vectors()) {
    const Key128 key = key_from_hex(v.key);
    const std::vector<uint8_t> message = from_hex(v.message);
    ASSERT_EQ(message.size(), (v.bits + 7) / 8);
    expect_mac_anywhere(message, v.bits, v.mac, [&](const uint8_t* m) {
      return detail::uia2(*GetParam(), key, v.count, uint32_t{v.bearer} << 27, v.dir, m, v.bits);
    });
    if (v.bits % 8 == 0) {
      ++whole_octets;
      EXPECT_EQ(Nia1(key, *GetParam()).mac(v.count, v.bearer, v.dir, message), v.mac);
    }
  }
  EXPECT_EQ(whole_octets, 3);  // sets 1, 4 and 7: note in C.4
}

// MUL as defined in Document 1 v2.1, 4.3.2-4.3.4.
uint64_t mul(uint64_t v, uint64_t p) {
  uint64_t result = 0;
  for (int i = 0; i < 64; ++i) {
    if (((p >> i) & 1) != 0) {
      result ^= v;
    }
    v = (v << 1) ^ ((v >> 63) != 0 ? 0x1b : 0);
  }
  return result;
}

TEST_P(Snow3gPath, Gf64MatchesDefinition) {
  std::mt19937_64 random(6);
  for (int round = 0; round < 2000; ++round) {
    const size_t words = random() % 40;
    const std::vector<uint8_t> data = random_bytes(random, 8 * words);
    uint64_t p = random();
    if (round < 64) {  // single bits and all ones reach every carry of the reduction
      p = round == 0 ? ~uint64_t{0} : uint64_t{1} << round;
    }
    const uint64_t start = random();
    uint64_t expected = start;
    for (size_t i = 0; i < words; ++i) {
      uint64_t m = 0;
      std::memcpy(&m, data.data() + 8 * i, 8);
      expected = mul(expected ^ __builtin_bswap64(m), p);
    }
    ASSERT_EQ(GetParam()->gf64_eval(start, p, data.data(), words), expected) << words << " words";
  }
}

TEST_P(Snow3gPath, KeystreamSizesAndAlignments) {
  std::mt19937_64 random(7);
  const Nea1 cipher(key_from_hex("000102030405060708090a0b0c0d0e0f"), *GetParam());
  constexpr size_t kMax = 300;
  std::vector<uint8_t> keystream(kMax);
  cipher.crypt(7, 3, 1, keystream);
  for (size_t size = 0; size <= kMax; ++size) {
    const size_t offset = random() % 64;
    std::vector<uint8_t> buffer = random_bytes(random, offset + size + 64);
    std::vector<uint8_t> expected = buffer;
    for (size_t i = 0; i < size; ++i) {
      expected[offset + i] ^= keystream[i];
    }
    cipher.crypt(7, 3, 1, std::span(buffer).subspan(offset, size));
    ASSERT_EQ(buffer, expected) << "size " << size << " offset " << offset;
  }
}

// 128-NEA1 and 128-NIA1 have no second implementation here: all paths on the same 20 000 packets.
TEST_P(Snow3gPath, EqualsScalarOnRandomPackets) {
  test::PacketStream stream;
  const Snow3gKernels& scalar = *detail::runnable_snow3g_kernels().front();
  ASSERT_STREQ(scalar.name, "scalar");
  for (size_t n = 0; n < test::PacketStream::kPackets;) {
    const Key128 key = stream.next_key();
    const Nea1 cipher(key, *GetParam());
    const Nea1 cipher_reference(key, scalar);
    const Nia1 integrity(key, *GetParam());
    const Nia1 integrity_reference(key, scalar);
    for (size_t i = 0; i < test::PacketStream::kPacketsPerKey; ++i, ++n) {
      const auto packet = stream.next_packet();
      const auto& [count, bearer, dir, plaintext] = packet;
      std::vector<uint8_t> a = plaintext;
      std::vector<uint8_t> b = plaintext;
      bool macs_equal = false;
      {
        const rt::RtScope scope;
        macs_equal = ct_equal(integrity.mac(count, bearer, dir, plaintext),
                              integrity_reference.mac(count, bearer, dir, plaintext));
        cipher.crypt(count, bearer, dir, a);
        cipher_reference.crypt(count, bearer, dir, b);
      }
      ASSERT_TRUE(macs_equal) << "packet " << n;
      ASSERT_EQ(a, b) << "packet " << n;
    }
  }
}

}  // namespace
}  // namespace gstack::crypto
