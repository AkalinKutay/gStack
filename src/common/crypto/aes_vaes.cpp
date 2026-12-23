#include <immintrin.h>

#include <bit>
#include <utility>

#include "common/crypto/aes_core.h"
#include "common/crypto/kernels.h"

namespace gstack::crypto::detail::vaes {
namespace {

struct Aes {
  using Block = __m256i;
  static constexpr size_t kWidth = 2 * kAesBlock;

  class Counter {
   public:
    explicit Counter(uint64_t nonce) noexcept
        : value_(_mm256_set_epi64x(1, std::bit_cast<int64_t>(nonce), 0,
                                   std::bit_cast<int64_t>(nonce))) {}
    Block next() noexcept {
      const __m256i swap_words = _mm256_broadcastsi128_si256(
          _mm_set_epi8(8, 9, 10, 11, 12, 13, 14, 15, 0, 1, 2, 3, 4, 5, 6, 7));
      const __m256i blocks = _mm256_shuffle_epi8(value_, swap_words);
      value_ = _mm256_add_epi64(value_, _mm256_set_epi64x(2, 0, 2, 0));
      return blocks;
    }

   private:
    __m256i value_;  // per 128-bit half: nonce below, block number above, both in host order
  };

  static Block load(const uint8_t* p) noexcept {
    return _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p));
  }
  static void store(uint8_t* p, Block b) noexcept {
    _mm256_storeu_si256(reinterpret_cast<__m256i*>(p), b);
  }
  static Block exclusive_or(Block a, Block b) noexcept { return _mm256_xor_si256(a, b); }

  template <size_t N>
  static void encrypt(const uint8_t* round_keys, Block (&blocks)[N]) noexcept {
    rounds(round_keys, blocks, std::make_index_sequence<N>{}, std::make_index_sequence<9>{});
  }

 private:
  static __m256i round_key(const uint8_t* round_keys, size_t round) noexcept {
    return _mm256_broadcastsi128_si256(
        _mm_loadu_si128(reinterpret_cast<const __m128i*>(round_keys + round * kAesBlock)));
  }

  // Unrolled: in a loop g++ copies every register once per round.
  template <size_t N, size_t... I, size_t... Round>
  static void rounds(const uint8_t* round_keys, Block (&b)[N], std::index_sequence<I...> blocks,
                     std::index_sequence<Round...> /*middle*/) noexcept {
    const __m256i first = round_key(round_keys, 0);
    ((b[I] = _mm256_xor_si256(b[I], first)), ...);
    (middle_round(round_key(round_keys, Round + 1), b, blocks), ...);
    const __m256i last = round_key(round_keys, 10);
    ((b[I] = _mm256_aesenclast_epi128(b[I], last)), ...);
  }
  template <size_t N, size_t... I>
  static void middle_round(__m256i key, Block (&b)[N],
                           std::index_sequence<I...> /*blocks*/) noexcept {
    ((b[I] = _mm256_aesenc_epi128(b[I], key)), ...);
  }
};

}  // namespace

void ctr_xor(const uint8_t* round_keys, uint64_t nonce, uint8_t* data, size_t size) noexcept {
  AesCtr<Aes>::ctr_xor(round_keys, nonce, data, size);
}

}  // namespace gstack::crypto::detail::vaes
