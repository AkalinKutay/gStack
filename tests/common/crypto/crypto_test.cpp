#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdlib>
#include <iterator>
#include <memory>
#include <new>
#include <numeric>
#include <span>
#include <string_view>
#include <variant>
#include <vector>

#include "common/arch/arch.h"
#include "common/crypto/cipher.h"
#include "common/crypto/integrity.h"
#include "common/crypto/kernels.h"
#include "common/crypto/modes.h"
#include "common/crypto/secret.h"
#include "tests/common/crypto/packet_stream.h"

namespace gstack::crypto {
namespace {

using test::from_hex;
using test::key_from_hex;

constexpr std::string_view kKey = "d3c5d592327fb11c4035c6680af8c6d1";

std::vector<uint8_t> flip(std::vector<uint8_t> octets, size_t bit) {
  octets[bit / 8] = static_cast<uint8_t>(octets[bit / 8] ^ (1U << (bit % 8)));
  return octets;
}

TEST(Secret, CompareFindsEveryDifference) {
  const std::vector<uint8_t> a = from_hex(kKey);
  EXPECT_TRUE(ct_equal(a, a));
  for (size_t bit = 0; bit < 8 * a.size(); ++bit) {
    EXPECT_FALSE(ct_equal(a, flip(a, bit))) << "bit " << bit;
  }
  EXPECT_FALSE(ct_equal(a, std::span(a).first(15)));
  EXPECT_TRUE(ct_equal(std::span<const uint8_t>(), std::span<const uint8_t>()));
}

template <size_t N>
void expect_key_compare_finds_every_difference() {
  std::vector<uint8_t> a(N);
  std::iota(a.begin(), a.end(), uint8_t{0x71});
  const auto key = [](std::span<const uint8_t> octets) {
    GSTACK_ASSERT(octets.size() == N);
    return SecretBytes<N>(octets.template first<N>());
  };
  EXPECT_TRUE(key(a) == key(a));
  for (size_t bit = 0; bit < 8 * N; ++bit) {
    EXPECT_FALSE(key(a) == key(flip(a, bit))) << "bit " << bit;
  }
}

TEST(Secret, KeyCompareFindsEveryDifference) {
  expect_key_compare_finds_every_difference<Key128::size()>();
  expect_key_compare_finds_every_difference<Key256::size()>();
}

TEST(Secret, MacCompareFindsEveryDifference) {
  for (const uint32_t mac : {0x00000000U, 0xffffffffU, 0x8a5c31e7U}) {
    EXPECT_TRUE(ct_equal(mac, mac));
    for (int bit = 0; bit < 32; ++bit) {
      EXPECT_FALSE(ct_equal(mac, mac ^ (uint32_t{1} << bit))) << "bit " << bit;
      EXPECT_FALSE(ct_equal(mac ^ (uint32_t{1} << bit), mac)) << "bit " << bit;
    }
  }
}

using Blocks = std::vector<std::vector<uint8_t>>;

Blocks split(std::span<const uint8_t> bytes) {
  Blocks blocks;
  for (size_t i = 0; i < bytes.size(); i += 16) {
    blocks.emplace_back(bytes.begin() + static_cast<ptrdiff_t>(i),
                        bytes.begin() + static_cast<ptrdiff_t>(i + 16));
  }
  return blocks;
}

// Destroys a T inside a buffer that outlives it and searches the buffer for the secrets.
template <class T, class Make>
void expect_wiped(Make make, const Blocks& secrets) {
  alignas(T) std::array<uint8_t, sizeof(T)> storage = {};
  T* object = new (storage.data()) T(make());
  const auto holds = [&](std::span<const uint8_t> bytes) {
    return std::search(storage.begin(), storage.end(), bytes.begin(), bytes.end()) != storage.end();
  };
  for (const auto& secret : secrets) {
    EXPECT_TRUE(holds(secret));  // or the search below would prove nothing
  }
  std::destroy_at(object);
  for (const auto& secret : secrets) {
    for (size_t i = 0; i < secret.size(); i += 4) {
      EXPECT_FALSE(holds(std::span(secret).subspan(i, 4)));
    }
  }
}

TEST(Secret, KeysAreZeroedWhenTheyDie) {
  const Key128 key = key_from_hex(kKey);
  const detail::CmacKey cmac = detail::make_cmac_key(detail::aes_kernels(), key);
  const Blocks key_block = split(key.bytes());
  const Blocks round_keys = split(cmac.round_keys.bytes());
  Blocks all = round_keys;
  all.push_back(split(cmac.k1.bytes()).front());
  all.push_back(split(cmac.k2.bytes()).front());
  ASSERT_EQ(all.size(), 13);

  expect_wiped<Key128>([&] { return Key128(key); }, key_block);
  expect_wiped<Nea1>([&] { return Nea1(key); }, key_block);
  expect_wiped<Nea2>([&] { return Nea2(key); }, round_keys);
  expect_wiped<Nia1>([&] { return Nia1(key); }, key_block);
  expect_wiped<Nia2>([&] { return Nia2(key); }, all);
}

// TS 33.501 V17.16.0 D.1
TEST(NullAlgorithms, LeaveDataAndReturnZero) {
  std::vector<uint8_t> data = from_hex(kKey);
  Nea0().crypt(1, 2, 1, data);
  EXPECT_EQ(data, from_hex(kKey));
  EXPECT_EQ(Nia0().mac(1, 2, 1, data), 0);
  const MacJob job{1, 2, 1, data};
  uint32_t macs[4] = {1, 2, 3, 4};
  Nia0().mac4({job, job, job, job}, macs);
  EXPECT_EQ(std::count(macs, macs + 4, uint32_t{0}), 4);
}

TEST(Factory, BuildsTheNamedAlgorithm) {
  const Key128 key = key_from_hex(kKey);
  const auto cipher = [&](CipherAlgorithm a) { return make_cipher(a, key); };
  EXPECT_TRUE(std::holds_alternative<Nea0>(cipher(CipherAlgorithm::kNea0)));
  EXPECT_TRUE(std::holds_alternative<Nea1>(cipher(CipherAlgorithm::kNea1)));
  EXPECT_TRUE(std::holds_alternative<Nea2>(cipher(CipherAlgorithm::kNea2)));
  EXPECT_TRUE(std::holds_alternative<Nia0>(make_integrity(IntegrityAlgorithm::kNia0, key)));
  EXPECT_TRUE(std::holds_alternative<Nia1>(make_integrity(IntegrityAlgorithm::kNia1, key)));
  EXPECT_TRUE(std::holds_alternative<Nia2>(make_integrity(IntegrityAlgorithm::kNia2, key)));

  // TS 33.401 V17.7.0 C.2.2, through the variant
  const std::vector<uint8_t> message = from_hex("484583d5afe082ae");
  const AnyIntegrity nia2 = make_integrity(IntegrityAlgorithm::kNia2, key);
  EXPECT_EQ(
      std::visit([&](const auto& nia) { return nia.mac(0x398a59b4, 0x1a, 1, message); }, nia2),
      0xb93787e6);
}

TEST(Nia1, Mac4EqualsMac) {
  const Nia1 integrity(key_from_hex(kKey));
  test::PacketStream stream;
  std::vector<test::PacketStream::Packet> packets;
  std::generate_n(std::back_inserter(packets), 4, [&] { return stream.next_packet(); });
  MacJob jobs[4];
  for (size_t i = 0; i < 4; ++i) {
    jobs[i] = {packets[i].count, packets[i].bearer, packets[i].dir, packets[i].data};
  }
  uint32_t macs[4] = {};
  integrity.mac4(jobs, macs);
  for (size_t i = 0; i < 4; ++i) {
    EXPECT_EQ(macs[i], integrity.mac(jobs[i].count, jobs[i].bearer, jobs[i].dir, jobs[i].message));
  }
}

TEST(CryptoDeathTest, RejectsFieldsWiderThanTheStandard) {
  testing::FLAGS_gtest_death_test_style = "threadsafe";
  const Key128 key = key_from_hex(kKey);
  std::vector<uint8_t> data(16);
  EXPECT_DEATH(Nea1(key).crypt(0, 32, 0, data), "bearer < 32");
  EXPECT_DEATH(Nea1(key).crypt(0, 0, 2, data), "dir < 2");
  EXPECT_DEATH(Nea2(key).crypt(0, 32, 0, data), "bearer < 32");
  EXPECT_DEATH(Nea2(key).crypt(0, 0, 2, data), "dir < 2");
  EXPECT_DEATH(static_cast<void>(Nia1(key).mac(0, 32, 0, data)), "bearer < 32");
  EXPECT_DEATH(static_cast<void>(Nia1(key).mac(0, 0, 2, data)), "dir < 2");
  EXPECT_DEATH(static_cast<void>(Nia2(key).mac(0, 32, 0, data)), "bearer < 32");
  EXPECT_DEATH(static_cast<void>(Nia2(key).mac(0, 0, 2, data)), "dir < 2");
}

std::string_view expected_aes(const arch::CpuFeatures& cpu) {
  return cpu.armce ? "armce" : cpu.vaes ? "vaes" : "aesni";
}

TEST(Selection, UsesTheAesOfTheCpuUnlessScalarIsRequested) {
  const char* mode = std::getenv("GSTACK_SIMD");  // NOLINT(concurrency-mt-unsafe)
  if (mode != nullptr && std::string_view(mode) == "scalar") {
    EXPECT_STREQ(detail::aes_kernels().name, "scalar");
    EXPECT_STREQ(detail::snow3g_kernels().name, "scalar");
    EXPECT_EQ(detail::runnable_aes_kernels().size(), 1);
    EXPECT_EQ(detail::runnable_snow3g_kernels().size(), 1);
  } else {
    const arch::CpuFeatures& cpu = arch::cpu_features();
    EXPECT_EQ(detail::aes_kernels().name, expected_aes(cpu));
    EXPECT_STREQ(detail::snow3g_kernels().name, cpu.armce ? "armce" : "aesni");
    EXPECT_EQ(detail::runnable_aes_kernels().size(), cpu.vaes ? 3 : 2);
    EXPECT_EQ(detail::runnable_snow3g_kernels().size(), 2);
  }
}

TEST(Selection, FollowsTheCpuFeatures) {
  arch::CpuFeatures cpu = arch::cpu_features();
  EXPECT_EQ(detail::choose_kernels(cpu, false).aes->name, expected_aes(cpu));
  cpu.vaes = false;
  EXPECT_EQ(detail::choose_kernels(cpu, false).aes->name, expected_aes(cpu));
  EXPECT_STREQ(detail::choose_kernels(cpu, true).aes->name, "scalar");
  EXPECT_STREQ(detail::choose_kernels(cpu, true).snow3g->name, "scalar");
}

TEST(CryptoDeathTest, StopsOnACpuWithoutAes) {
  testing::FLAGS_gtest_death_test_style = "threadsafe";
  arch::CpuFeatures cpu = arch::cpu_features();
  cpu.aesni = false;
  cpu.armce = false;
  EXPECT_DEATH(detail::choose_kernels(cpu, false), "this CPU has no AES");
  EXPECT_STREQ(detail::choose_kernels(cpu, true).aes->name, "scalar");
}

}  // namespace
}  // namespace gstack::crypto
