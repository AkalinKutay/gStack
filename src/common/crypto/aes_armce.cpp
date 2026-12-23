#include <arm_neon.h>

#include <cstring>
#include <utility>

#include "common/crypto/aes_core.h"
#include "common/crypto/kernels.h"
#include "common/crypto/secret.h"

namespace gstack::crypto::detail::armce {
namespace {

struct Aes {
  using Block = uint8x16_t;
  static constexpr size_t kWidth = kAesBlock;

  class Counter {
   public:
    explicit Counter(uint64_t nonce) noexcept
        : value_(vcombine_u64(vcreate_u64(nonce), vcreate_u64(0))) {}
    Block next() noexcept {
      const uint8x16_t block = vrev64q_u8(vreinterpretq_u8_u64(value_));
      value_ = vaddq_u64(value_, vcombine_u64(vcreate_u64(0), vcreate_u64(1)));
      return block;
    }

   private:
    uint64x2_t value_;  // low half: nonce, high half: block number, both in host order
  };

  static Block zero() noexcept { return vdupq_n_u8(0); }
  static Block load(const uint8_t* p) noexcept { return vld1q_u8(p); }
  static void store(uint8_t* p, Block b) noexcept { vst1q_u8(p, b); }
  static Block exclusive_or(Block a, Block b) noexcept { return veorq_u8(a, b); }
  static uint32_t first_word(Block b) noexcept {
    return vgetq_lane_u32(vreinterpretq_u32_u8(vrev32q_u8(b)), 0);
  }

  template <size_t N>
  static void encrypt(const uint8_t* round_keys, Block (&blocks)[N]) noexcept {
    rounds(round_keys, blocks, std::make_index_sequence<N>{}, std::make_index_sequence<9>{});
  }

 private:
  // AESE adds the key at the start of the round, so the keys are used one round earlier than in
  // FIPS 197 and the last one is added separately. Unrolled: in a loop g++ copies every block once
  // per round.
  template <size_t N, size_t... I, size_t... Round>
  static void rounds(const uint8_t* round_keys, Block (&b)[N], std::index_sequence<I...> blocks,
                     std::index_sequence<Round...> /*middle*/) noexcept {
    (middle_round(load(round_keys + Round * kAesBlock), b, blocks), ...);
    const uint8x16_t before_last = vld1q_u8(round_keys + 9 * kAesBlock);
    const uint8x16_t last = vld1q_u8(round_keys + 10 * kAesBlock);
    ((b[I] = veorq_u8(vaeseq_u8(b[I], before_last), last)), ...);
  }
  template <size_t N, size_t... I>
  static void middle_round(uint8x16_t key, Block (&b)[N],
                           std::index_sequence<I...> /*blocks*/) noexcept {
    ((b[I] = vaesmcq_u8(vaeseq_u8(b[I], key))), ...);
  }
};

// SubBytes on four bytes: with equal columns the ShiftRows inside AESE changes nothing.
uint32_t sub_word(uint32_t w) noexcept {
  return vgetq_lane_u32(
      vreinterpretq_u32_u8(vaeseq_u8(vreinterpretq_u8_u32(vdupq_n_u32(w)), vdupq_n_u8(0))), 0);
}

}  // namespace

// FIPS 197, 5.2
void expand_key(const uint8_t* key, uint8_t* round_keys) noexcept {
  uint32_t w[4];
  std::memcpy(w, key, sizeof(w));
  std::memcpy(round_keys, w, sizeof(w));
  uint32_t rcon = 1;
  for (size_t round = 1; round <= 10; ++round) {
    w[0] ^= sub_word((w[3] >> 8) | (w[3] << 24)) ^ rcon;
    w[1] ^= w[0];
    w[2] ^= w[1];
    w[3] ^= w[2];
    std::memcpy(round_keys + round * kAesBlock, w, sizeof(w));
    rcon = (rcon << 1) ^ ((rcon >> 7) * 0x11b);
  }
  secure_zero(w, sizeof(w));
}

void encrypt_block(const uint8_t* round_keys, const uint8_t* in, uint8_t* out) noexcept {
  Aes::Block block[1] = {vld1q_u8(in)};
  Aes::encrypt(round_keys, block);
  vst1q_u8(out, block[0]);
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

}  // namespace gstack::crypto::detail::armce
