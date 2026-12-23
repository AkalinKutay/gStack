#include <immintrin.h>

#include <bit>
#include <utility>

#include "common/crypto/aes_core.h"
#include "common/crypto/kernels.h"

namespace gstack::crypto::detail::aesni {
namespace {

__m128i load_block(const uint8_t* p) noexcept {
  return _mm_loadu_si128(reinterpret_cast<const __m128i*>(p));
}
void store_block(uint8_t* p, __m128i b) noexcept {
  _mm_storeu_si128(reinterpret_cast<__m128i*>(p), b);
}

struct Aes {
  using Block = __m128i;
  static constexpr size_t kWidth = kAesBlock;

  class Counter {
   public:
    explicit Counter(uint64_t nonce) noexcept
        : value_(_mm_cvtsi64_si128(std::bit_cast<int64_t>(nonce))) {}
    Block next() noexcept {
      const __m128i swap_words = _mm_set_epi8(8, 9, 10, 11, 12, 13, 14, 15, 0, 1, 2, 3, 4, 5, 6, 7);
      const __m128i block = _mm_shuffle_epi8(value_, swap_words);
      value_ = _mm_add_epi64(value_, _mm_set_epi64x(1, 0));
      return block;
    }

   private:
    __m128i value_;  // low half: nonce, high half: block number, both in host order
  };

  static Block zero() noexcept { return _mm_setzero_si128(); }
  static Block load(const uint8_t* p) noexcept { return load_block(p); }
  static void store(uint8_t* p, Block b) noexcept { store_block(p, b); }
  static Block exclusive_or(Block a, Block b) noexcept { return _mm_xor_si128(a, b); }
  static uint32_t first_word(Block b) noexcept {
    return __builtin_bswap32(std::bit_cast<uint32_t>(_mm_cvtsi128_si32(b)));
  }

  template <size_t N>
  static void encrypt(const uint8_t* round_keys, Block (&blocks)[N]) noexcept {
    rounds(round_keys, blocks, std::make_index_sequence<N>{}, std::make_index_sequence<9>{});
  }

 private:
  // Unrolled: in a loop g++ copies every block once per round.
  template <size_t N, size_t... I, size_t... Round>
  static void rounds(const uint8_t* round_keys, Block (&b)[N], std::index_sequence<I...> blocks,
                     std::index_sequence<Round...> /*middle*/) noexcept {
    const __m128i first = load_block(round_keys);
    ((b[I] = _mm_xor_si128(b[I], first)), ...);
    (middle_round(load_block(round_keys + (Round + 1) * kAesBlock), b, blocks), ...);
    const __m128i last = load_block(round_keys + 10 * kAesBlock);
    ((b[I] = _mm_aesenclast_si128(b[I], last)), ...);
  }
  template <size_t N, size_t... I>
  static void middle_round(__m128i key, Block (&b)[N],
                           std::index_sequence<I...> /*blocks*/) noexcept {
    ((b[I] = _mm_aesenc_si128(b[I], key)), ...);
  }
};

template <int kRcon>
__m128i next_round_key(__m128i key) noexcept {
  const __m128i word = _mm_shuffle_epi32(_mm_aeskeygenassist_si128(key, kRcon), 0xff);
  key = _mm_xor_si128(key, _mm_slli_si128(key, 4));
  key = _mm_xor_si128(key, _mm_slli_si128(key, 8));
  return _mm_xor_si128(key, word);
}

}  // namespace

// FIPS 197, 5.2
void expand_key(const uint8_t* key, uint8_t* round_keys) noexcept {
  __m128i k = load_block(key);
  store_block(round_keys, k);
  store_block(round_keys + 16, k = next_round_key<0x01>(k));
  store_block(round_keys + 32, k = next_round_key<0x02>(k));
  store_block(round_keys + 48, k = next_round_key<0x04>(k));
  store_block(round_keys + 64, k = next_round_key<0x08>(k));
  store_block(round_keys + 80, k = next_round_key<0x10>(k));
  store_block(round_keys + 96, k = next_round_key<0x20>(k));
  store_block(round_keys + 112, k = next_round_key<0x40>(k));
  store_block(round_keys + 128, k = next_round_key<0x80>(k));
  store_block(round_keys + 144, k = next_round_key<0x1b>(k));
  store_block(round_keys + 160, next_round_key<0x36>(k));
}

void encrypt_block(const uint8_t* round_keys, const uint8_t* in, uint8_t* out) noexcept {
  Aes::Block block[1] = {load_block(in)};
  Aes::encrypt(round_keys, block);
  store_block(out, block[0]);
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

}  // namespace gstack::crypto::detail::aesni
