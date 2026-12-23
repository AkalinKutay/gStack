#include <gtest/gtest.h>
#include <immintrin.h>

#include "common/arch/arch.h"

#if !defined(__GFNI__)
#error "suffix _gfni must enable GFNI"
#endif

namespace gstack::isa {
namespace {

TEST(IsaGfni, FieldProduct) {
  if (!arch::cpu_features().gfni) {
    GTEST_SKIP() << "CPU without GFNI";
  }
  // FIPS 197 section 4.2: {57} * {83} = {c1}.
  const __m256i r =
      _mm256_gf2p8mul_epi8(_mm256_set1_epi8(0x57), _mm256_set1_epi8(static_cast<char>(0x83)));
  EXPECT_EQ(_mm256_extract_epi8(r, 0) & 0xFF, 0xC1);
  EXPECT_EQ(_mm256_extract_epi8(r, 31) & 0xFF, 0xC1);
}

}  // namespace
}  // namespace gstack::isa
