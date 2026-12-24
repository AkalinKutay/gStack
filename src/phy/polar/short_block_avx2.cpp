#include <immintrin.h>

#include <bit>

#include "phy/polar/short_block_kernels.h"

namespace gstack::phy::detail {
namespace {

__m256i load(const int16_t* from) noexcept {
  return _mm256_load_si256(reinterpret_cast<const __m256i*>(from));
}

// Walsh-Hadamard transform of 16 values in natural order.
__m256i transform(__m256i x) noexcept {
  __m256i swapped = _mm256_permute2x128_si256(x, x, 0x01);
  x = _mm256_blend_epi32(_mm256_add_epi16(x, swapped), _mm256_sub_epi16(swapped, x), 0xF0);
  swapped = _mm256_shuffle_epi32(x, 0x4E);
  x = _mm256_blend_epi32(_mm256_add_epi16(x, swapped), _mm256_sub_epi16(swapped, x), 0xCC);
  swapped = _mm256_shuffle_epi32(x, 0xB1);
  x = _mm256_blend_epi32(_mm256_add_epi16(x, swapped), _mm256_sub_epi16(swapped, x), 0xAA);
  swapped = _mm256_shufflehi_epi16(_mm256_shufflelo_epi16(x, 0xB1), 0xB1);
  return _mm256_blend_epi16(_mm256_add_epi16(x, swapped), _mm256_sub_epi16(swapped, x), 0xAA);
}

ShortBlockPeak find_peak(const ShortBlockInput& input, uint32_t n_masks,
                         uint32_t n_walsh) noexcept {
  const __m256i first = load(&input.llr[0]);
  const __m256i second = load(&input.llr[16]);
  const __m256i numbers = _mm256_setr_epi16(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15);
  const auto last = static_cast<int16_t>(n_walsh);
  const __m256i used_first = _mm256_cmpgt_epi16(_mm256_set1_epi16(last), numbers);
  const __m256i used_second =
      _mm256_cmpgt_epi16(_mm256_set1_epi16(static_cast<int16_t>(last - 16)), numbers);

  ShortBlockPeak peak{.value = 0, .mask = 0, .walsh = 0};
  int32_t highest = 0;
  for (uint32_t mask = 0; mask < n_masks; ++mask) {
    const __m256i a = _mm256_sign_epi16(first, load(&kShortBlockSigns[mask][0]));
    const __m256i b = _mm256_sign_epi16(second, load(&kShortBlockSigns[mask][16]));
    const __m256i low = transform(_mm256_add_epi16(a, b));
    const __m256i high = transform(_mm256_sub_epi16(a, b));
    const __m256i low_magnitude = _mm256_and_si256(_mm256_abs_epi16(low), used_first);
    const __m256i high_magnitude = _mm256_and_si256(_mm256_abs_epi16(high), used_second);
    const __m256i larger = _mm256_max_epi16(low_magnitude, high_magnitude);
    const __m128i largest =
        _mm_max_epi16(_mm256_castsi256_si128(larger), _mm256_extracti128_si256(larger, 1));
    // The only horizontal minimum instruction, on the complement.
    const __m128i complement = _mm_xor_si128(largest, _mm_set1_epi16(-1));
    const int32_t value = 0xFFFF - _mm_extract_epi16(_mm_minpos_epu16(complement), 0);
    if (value <= highest) {
      continue;
    }
    highest = value;
    const __m256i wanted = _mm256_set1_epi16(static_cast<int16_t>(value));
    // Lanes of packs are 0, 2, 1, 3 quarters of (low, high).
    const __m256i hits =
        _mm256_permute4x64_epi64(_mm256_packs_epi16(_mm256_cmpeq_epi16(low_magnitude, wanted),
                                                    _mm256_cmpeq_epi16(high_magnitude, wanted)),
                                 0xD8);
    const auto walsh =
        static_cast<uint32_t>(std::countr_zero(static_cast<uint32_t>(_mm256_movemask_epi8(hits))));
    alignas(32) std::array<int16_t, 32> values{};
    _mm256_store_si256(reinterpret_cast<__m256i*>(&values[0]), low);
    _mm256_store_si256(reinterpret_cast<__m256i*>(&values[16]), high);
    peak = {.value = values[walsh], .mask = mask, .walsh = walsh};
  }
  return peak;
}

}  // namespace

namespace avx2 {
const ShortBlockKernels kShortBlock{"avx2", find_peak};
}  // namespace avx2

}  // namespace gstack::phy::detail
