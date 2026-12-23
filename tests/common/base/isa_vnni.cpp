#include <gtest/gtest.h>
#include <immintrin.h>

#include "common/arch/arch.h"

#if !defined(__AVXVNNI__) || defined(__AVX512VNNI__)
#error "suffix _vnni must enable AVX-VNNI only"
#endif

namespace gstack::isa {
namespace {

TEST(IsaVnni, DotProduct) {
  if (!arch::cpu_features().vnni) {
    GTEST_SKIP() << "CPU without AVX-VNNI";
  }
  // Per 32-bit lane: 100 + 4 * (200 * -3); 16-bit intermediate results would saturate in maddubs.
  const __m256i r = _mm256_dpbusd_avx_epi32(
      _mm256_set1_epi32(100), _mm256_set1_epi8(static_cast<char>(200)), _mm256_set1_epi8(-3));
  EXPECT_EQ(_mm256_extract_epi32(r, 0), -2300);
  EXPECT_EQ(_mm256_extract_epi32(r, 7), -2300);
}

}  // namespace
}  // namespace gstack::isa
