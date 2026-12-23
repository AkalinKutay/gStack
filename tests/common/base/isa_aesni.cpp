#include <gtest/gtest.h>
#include <immintrin.h>

#include "common/arch/arch.h"
#include "tests/common/base/isa.h"

#if !defined(__AES__) || !defined(__PCLMUL__) || defined(__VAES__)
#error "suffix _aesni must enable AES-NI and PCLMULQDQ only"
#endif

namespace gstack::isa {
namespace {

__m128i load(const std::array<uint8_t, 16>& block) {
  return _mm_loadu_si128(reinterpret_cast<const __m128i*>(block.data()));
}

TEST(IsaAesni, RoundAndCarrylessProduct) {
  if (!arch::cpu_features().aesni) {
    GTEST_SKIP() << "CPU without AES-NI";
  }
  std::array<uint8_t, 16> out{};
  _mm_storeu_si128(reinterpret_cast<__m128i*>(out.data()),
                   _mm_aesenc_si128(load(kAesState), load(kAesRoundKey)));
  EXPECT_EQ(out, kAesResult);

  const uint64_t a = 0x8000'0000'1234'5678;
  const uint64_t b = 0xFEDC'BA98'7654'3211;
  const __m128i p = _mm_clmulepi64_si128(_mm_set_epi64x(0, static_cast<int64_t>(a)),
                                         _mm_set_epi64x(0, static_cast<int64_t>(b)), 0);
  const Product got{static_cast<uint64_t>(_mm_cvtsi128_si64(p)),
                    static_cast<uint64_t>(_mm_extract_epi64(p, 1))};
  EXPECT_EQ(got, carryless_multiply(a, b));
}

}  // namespace
}  // namespace gstack::isa
