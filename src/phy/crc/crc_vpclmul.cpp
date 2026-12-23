#include <immintrin.h>

#include <cstring>

#include "phy/crc/kernels.h"

// Folding with carry-less multiplication, then Barrett reduction (V. Gopal et al., "Fast CRC
// Computation for Generic Polynomials Using PCLMULQDQ Instruction", Intel 323102, 2009).
namespace gstack::phy::detail::vpclmul {
namespace {

uint64_t load_be64(const uint8_t* data) noexcept {
  uint64_t value = 0;
  std::memcpy(&value, data, sizeof(value));
  return __builtin_bswap64(value);
}

uint64_t load_be32(const uint8_t* data) noexcept {
  uint32_t value = 0;
  std::memcpy(&value, data, sizeof(value));
  return __builtin_bswap32(value);
}

// 1 to 16 bytes as a number, the last byte lowest. The loads overlap instead of reading beyond.
__m128i load_short(const uint8_t* data, size_t size) noexcept {
  uint64_t high = 0;
  uint64_t low = 0;
  if (size > 8) {
    high = load_be64(data) >> (8 * (16 - size));
    low = load_be64(data + size - 8);
  } else if (size >= 4) {
    low = (load_be32(data) << (8 * (size - 4))) | load_be32(data + size - 4);
  } else {
    const size_t middle = size / 2;
    low = (uint64_t{data[0]} << (8 * (size - 1))) |
          (uint64_t{data[middle]} << (8 * (size - 1 - middle))) | data[size - 1];
  }
  return _mm_set_epi64x(static_cast<int64_t>(high), static_cast<int64_t>(low));
}

__m128i load_16(const uint8_t* data) noexcept {
  const __m128i reverse = _mm_set_epi8(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15);
  return _mm_shuffle_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(data)), reverse);
}

// Two numbers of 16 bytes, the first one in the low lane.
__m256i load_32(const uint8_t* data) noexcept {
  const __m256i reverse = _mm256_broadcastsi128_si256(
      _mm_set_epi8(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15));
  return _mm256_shuffle_epi8(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(data)), reverse);
}

__m128i load_pair(const uint64_t (&pair)[2]) noexcept {
  return _mm_load_si128(reinterpret_cast<const __m128i*>(pair));
}

__m128i fold(__m128i block, __m128i by) noexcept {
  return _mm_xor_si128(_mm_clmulepi64_si128(block, by, 0x00),
                       _mm_clmulepi64_si128(block, by, 0x11));
}

__m256i fold(__m256i blocks, __m256i by) noexcept {
  return _mm256_xor_si256(_mm256_clmulepi64_epi128(blocks, by, 0x00),
                          _mm256_clmulepi64_epi128(blocks, by, 0x11));
}

// block * D^32 mod P.
uint32_t reduce(const CrcConstants& constants, __m128i block) noexcept {
  const __m128i by = load_pair(constants.reduce);
  const __m128i barrett = load_pair(constants.barrett);
  // The upper half shrinks from 64 to 32 bits, and those to none.
  const __m128i low_half = _mm_srli_si128(_mm_slli_si128(block, 8), 4);
  const __m128i bits96 = _mm_xor_si128(_mm_clmulepi64_si128(block, by, 0x11), low_half);
  const __m128i high32 = _mm_srli_si128(bits96, 8);
  const __m128i bits64 = _mm_xor_si128(_mm_clmulepi64_si128(high32, by, 0x00), bits96);
  // Barrett on the low 64 bits; the upper half of bits64 is left over and never used.
  const __m128i estimate = _mm_clmulepi64_si128(_mm_srli_epi64(bits64, 32), barrett, 0x10);
  const __m128i multiple = _mm_clmulepi64_si128(_mm_srli_epi64(estimate, 32), barrett, 0x00);
  return static_cast<uint32_t>(_mm_cvtsi128_si32(_mm_xor_si128(bits64, multiple)));
}

}  // namespace

uint32_t remainder(const CrcConstants& constants, const uint8_t* data, size_t size) noexcept {
  if (size <= 16) {
    return size == 0 ? 0 : reduce(constants, load_short(data, size));
  }
  // Zeros in front of a sequence do not change the remainder: the odd part goes first, filled up
  // with zeros, and only whole blocks follow it.
  const size_t head = (size - 1) % 32 + 1;
  __m128i first = _mm_setzero_si128();
  __m128i second;
  if (head <= 16) {
    second = load_short(data, head);
  } else {
    first = load_short(data, head - 16);
    second = load_16(data + head - 16);
  }
  __m256i sum = _mm256_set_m128i(second, first);
  const uint8_t* const end = data + size;
  data += head;

  const __m256i by_256 = _mm256_broadcastsi128_si256(load_pair(constants.fold_256));
  // Four independent sums hide the latency of the multiplication; at least one round of them.
  if (end - data >= 96 + 128) {
    const __m256i by_1024 = _mm256_broadcastsi128_si256(load_pair(constants.fold_1024));
    __m256i sum1 = load_32(data);
    __m256i sum2 = load_32(data + 32);
    __m256i sum3 = load_32(data + 64);
    data += 96;
    do {
      sum = _mm256_xor_si256(fold(sum, by_1024), load_32(data));
      sum1 = _mm256_xor_si256(fold(sum1, by_1024), load_32(data + 32));
      sum2 = _mm256_xor_si256(fold(sum2, by_1024), load_32(data + 64));
      sum3 = _mm256_xor_si256(fold(sum3, by_1024), load_32(data + 96));
      data += 128;
    } while (end - data >= 128);
    sum = _mm256_xor_si256(fold(sum, by_256), sum1);
    sum = _mm256_xor_si256(fold(sum, by_256), sum2);
    sum = _mm256_xor_si256(fold(sum, by_256), sum3);
  }
  for (; data != end; data += 32) {
    sum = _mm256_xor_si256(fold(sum, by_256), load_32(data));
  }
  const __m128i high = fold(_mm256_castsi256_si128(sum), load_pair(constants.fold_128));
  return reduce(constants, _mm_xor_si128(high, _mm256_extracti128_si256(sum, 1)));
}

}  // namespace gstack::phy::detail::vpclmul
