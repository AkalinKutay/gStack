#include <gtest/gtest.h>
#include <immintrin.h>

#include "common/arch/arch.h"
#include "tests/common/base/isa.h"

#if !defined(__VAES__) || !defined(__AES__)
#error "suffix _vaes must enable VAES"
#endif

namespace gstack::isa {
namespace {

TEST(IsaVaes, RoundInBothLanes) {
  if (!arch::cpu_features().vaes) {
    GTEST_SKIP() << "CPU without VAES";
  }
  const auto broadcast = [](const std::array<uint8_t, 16>& block) {
    return _mm256_broadcastsi128_si256(
        _mm_loadu_si128(reinterpret_cast<const __m128i*>(block.data())));
  };
  std::array<std::array<uint8_t, 16>, 2> out{};
  _mm256_storeu_si256(reinterpret_cast<__m256i*>(out.data()),
                      _mm256_aesenc_epi128(broadcast(kAesState), broadcast(kAesRoundKey)));
  EXPECT_EQ(out[0], kAesResult);
  EXPECT_EQ(out[1], kAesResult);
}

}  // namespace
}  // namespace gstack::isa
