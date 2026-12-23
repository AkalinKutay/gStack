#include <gtest/gtest.h>
#include <immintrin.h>

#include "common/arch/arch.h"
#include "tests/common/base/isa.h"

#if !defined(__VPCLMULQDQ__) || !defined(__PCLMUL__)
#error "suffix _vpclmul must enable VPCLMULQDQ"
#endif

namespace gstack::isa {
namespace {

TEST(IsaVpclmul, ProductInBothLanes) {
  if (!arch::cpu_features().vpclmul) {
    GTEST_SKIP() << "CPU without VPCLMULQDQ";
  }
  const uint64_t a = 0xC96C'5795'D787'0F42;
  const uint64_t b = 0x9E37'79B9'7F4A'7C15;
  std::array<Product, 2> out{};
  _mm256_storeu_si256(reinterpret_cast<__m256i*>(out.data()),
                      _mm256_clmulepi64_epi128(_mm256_set1_epi64x(static_cast<int64_t>(a)),
                                               _mm256_set1_epi64x(static_cast<int64_t>(b)), 0));
  EXPECT_EQ(out[0], carryless_multiply(a, b));
  EXPECT_EQ(out[1], carryless_multiply(a, b));
}

}  // namespace
}  // namespace gstack::isa
