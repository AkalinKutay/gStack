#include <bit>
#include <cstring>
#include <utility>

#include "common/crypto/aes_core.h"
#include "common/crypto/gf256.h"
#include "common/crypto/kernels.h"
#include "common/crypto/secret.h"

namespace gstack::crypto::detail::scalar {
namespace {

static_assert(std::endian::native == std::endian::little);

constexpr size_t kRounds = 10;  // FIPS 197, AES-128

uint32_t sub_word(uint32_t w) noexcept {
  const uint8_t* s = kRijndaelSbox.v;
  return uint32_t{s[w & 0xff]} | (uint32_t{s[(w >> 8) & 0xff]} << 8) |
         (uint32_t{s[(w >> 16) & 0xff]} << 16) | (uint32_t{s[w >> 24]} << 24);
}

struct Aes {
  static constexpr size_t kWidth = kAesBlock;
  struct Block {
    uint32_t column[4];  // little-endian: row 0 in the low byte
  };

  class Counter {
   public:
    explicit Counter(uint64_t nonce) noexcept : nonce_(__builtin_bswap64(nonce)) {}
    Block next() noexcept {
      const uint64_t words[2] = {nonce_, __builtin_bswap64(index_++)};
      return std::bit_cast<Block>(words);
    }

   private:
    uint64_t nonce_;
    uint64_t index_ = 0;
  };

  static Block zero() noexcept { return {}; }
  static Block load(const uint8_t* p) noexcept {
    Block b = {};
    std::memcpy(&b, p, sizeof(b));
    return b;
  }
  static void store(uint8_t* p, const Block& b) noexcept { std::memcpy(p, &b, sizeof(b)); }
  static Block exclusive_or(const Block& a, const Block& b) noexcept {
    return {{a.column[0] ^ b.column[0], a.column[1] ^ b.column[1], a.column[2] ^ b.column[2],
             a.column[3] ^ b.column[3]}};
  }
  static uint32_t first_word(const Block& b) noexcept { return __builtin_bswap32(b.column[0]); }

  template <size_t N>
  static void encrypt(const uint8_t* round_keys, Block (&blocks)[N]) noexcept {
    for (Block& block : blocks) block = encrypt_one(round_keys, block);
  }

 private:
  static Block encrypt_one(const uint8_t* round_keys, Block b) noexcept {
    b = exclusive_or(b, load(round_keys));
    for (size_t round = 1; round < kRounds; ++round) {
      const Block mixed = {{mix(b, 0), mix(b, 1), mix(b, 2), mix(b, 3)}};
      b = exclusive_or(mixed, load(round_keys + round * kAesBlock));
    }
    const Block last = {{sub_word(shift_rows(b, 0)), sub_word(shift_rows(b, 1)),
                         sub_word(shift_rows(b, 2)), sub_word(shift_rows(b, 3))}};
    return exclusive_or(last, load(round_keys + kRounds * kAesBlock));
  }
  // Column i after ShiftRows: row r comes from column i + r.
  static uint32_t shift_rows(const Block& b, size_t i) noexcept {
    return (b.column[i] & 0xff) | (b.column[(i + 1) % 4] & 0xff00) |
           (b.column[(i + 2) % 4] & 0xff0000) | (b.column[(i + 3) % 4] & 0xff000000);
  }
  static uint32_t mix(const Block& b, size_t i) noexcept {
    const uint32_t* t = kRijndaelMix.v;
    return t[b.column[i] & 0xff] ^ std::rotl(t[(b.column[(i + 1) % 4] >> 8) & 0xff], 8) ^
           std::rotl(t[(b.column[(i + 2) % 4] >> 16) & 0xff], 16) ^
           std::rotl(t[b.column[(i + 3) % 4] >> 24], 24);
  }
};

}  // namespace

// FIPS 197, 5.2
void expand_key(const uint8_t* key, uint8_t* round_keys) noexcept {
  uint32_t w[4];
  std::memcpy(w, key, sizeof(w));
  std::memcpy(round_keys, w, sizeof(w));
  uint32_t rcon = 1;
  for (size_t round = 1; round <= kRounds; ++round) {
    w[0] ^= sub_word(std::rotr(w[3], 8)) ^ rcon;
    w[1] ^= w[0];
    w[2] ^= w[1];
    w[3] ^= w[2];
    std::memcpy(round_keys + round * kAesBlock, w, sizeof(w));
    rcon = (rcon << 1) ^ ((rcon >> 7) * 0x11b);
  }
  secure_zero(w, sizeof(w));
}

void encrypt_block(const uint8_t* round_keys, const uint8_t* in, uint8_t* out) noexcept {
  Aes::Block block[1] = {Aes::load(in)};
  Aes::encrypt(round_keys, block);
  Aes::store(out, block[0]);
}

void ctr_xor(const uint8_t* round_keys, uint64_t nonce, uint8_t* data, size_t size) noexcept {
  AesCtr<Aes>::ctr_xor(round_keys, nonce, data, size);
}

uint32_t cbc_mac(const uint8_t* round_keys, const CbcMacJob& job) noexcept {
  return AesCbcMac<Aes>::cbc_mac(round_keys, job);
}

void cbc_mac4(const uint8_t* round_keys, const CbcMacJob* jobs, uint32_t* macs) noexcept {
  AesCbcMac<Aes>::cbc_mac4(round_keys, jobs, macs);
}

}  // namespace gstack::crypto::detail::scalar
