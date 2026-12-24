#pragma once

#include <array>
#include <cstdint>
#include <random>
#include <span>
#include <string_view>
#include <vector>

#include "common/crypto/secret.h"
#include "common/types.h"

namespace gstack::crypto::test {

inline std::vector<uint8_t> from_hex(std::string_view hex) {
  const auto digit = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
  std::vector<uint8_t> bytes(hex.size() / 2);
  for (size_t i = 0; i < bytes.size(); ++i) {
    bytes[i] = static_cast<uint8_t>(digit(hex[2 * i]) * 16 + digit(hex[2 * i + 1]));
  }
  return bytes;
}

inline Key128 key_from_hex(std::string_view hex) {
  const std::vector<uint8_t> bytes = from_hex(hex);
  GSTACK_ASSERT(bytes.size() == Key128::size());
  return Key128(std::span<const uint8_t, 16>(bytes));
}

// 20 000 packets, the same on every platform; a new key every 100 packets. Three packets per key
// reach beyond 256 counter blocks, up to the largest PDCP SDU (TS 38.323 V17.5.0 4.3.1); a third of
// the others is short, because there the block boundaries lie close together.
class PacketStream {
 public:
  static constexpr size_t kPackets = 20'000;
  static constexpr size_t kPacketsPerKey = 100;
  static constexpr std::array<size_t, 3> kLargeSizes = {4096, 4097, 9000};

  struct Packet {
    uint32_t count = 0;
    uint8_t bearer = 0;
    uint8_t dir = 0;
    std::vector<uint8_t> data;
  };

  Key128 next_key() {
    Key128 key;
    fill(key.bytes());
    return key;
  }

  Packet next_packet() {
    const uint64_t bits = random_();
    Packet packet;
    packet.count = static_cast<uint32_t>(bits >> 32);
    packet.bearer = static_cast<uint8_t>(bits & 31);
    packet.dir = static_cast<uint8_t>((bits >> 5) & 1);
    const size_t position = packets_++ % kPacketsPerKey;
    if (position < kLargeSizes.size()) {
      packet.data.resize(kLargeSizes[position]);
    } else {
      packet.data.resize(1 + ((bits >> 6) & 0xffffff) % (position % 3 == 0 ? 160 : 1500));
    }
    fill(packet.data);
    return packet;
  }

 private:
  void fill(std::span<uint8_t> out) {
    for (size_t i = 0; i < out.size(); i += 8) {
      const uint64_t bits = random_();
      for (size_t j = i; j < out.size() && j < i + 8; ++j) {
        out[j] = static_cast<uint8_t>(bits >> (8 * (j - i)));
      }
    }
  }

  std::mt19937_64 random_{20261223};
  size_t packets_ = 0;
};

// FNV-1a, 64 bits.
class Digest {
 public:
  void add(std::span<const uint8_t> bytes) noexcept {
    for (const uint8_t byte : bytes) {
      value_ = (value_ ^ byte) * 0x100000001b3;
    }
  }
  void add(uint32_t word) noexcept {
    const std::array<uint8_t, 4> bytes = {
        static_cast<uint8_t>(word >> 24), static_cast<uint8_t>(word >> 16),
        static_cast<uint8_t>(word >> 8), static_cast<uint8_t>(word)};
    add(bytes);
  }
  uint64_t value() const noexcept { return value_; }

 private:
  uint64_t value_ = 0xcbf29ce484222325;
};

// Digests of the OpenSSL results for one key of PacketStream: NEA2 ciphertexts and NIA2 MACs of the
// plaintexts. Lets targets without OpenSSL run the same comparison; openssl_test keeps it honest.
struct OpensslReference {
  uint64_t nea2;
  uint64_t nia2;
};
std::span<const OpensslReference> openssl_reference() noexcept;

}  // namespace gstack::crypto::test
