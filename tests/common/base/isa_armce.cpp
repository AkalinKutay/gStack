#include <arm_neon.h>
#include <gtest/gtest.h>

#include "common/arch/arch.h"
#include "tests/common/base/isa.h"

#if !defined(__ARM_FEATURE_CRYPTO)
#error "suffix _armce must enable the crypto extension"
#endif

namespace gstack::isa {
namespace {

TEST(IsaArmce, RoundAndCarrylessProduct) {
  if (!arch::cpu_features().armce) {
    GTEST_SKIP() << "CPU without the crypto extension";
  }
  // AESE adds its key before SubBytes, so the round key of the FIPS round is a separate XOR.
  std::array<uint8_t, 16> out{};
  const uint8x16_t round = vaesmcq_u8(vaeseq_u8(vld1q_u8(kAesState.data()), vdupq_n_u8(0)));
  vst1q_u8(out.data(), veorq_u8(round, vld1q_u8(kAesRoundKey.data())));
  EXPECT_EQ(out, kAesResult);

  const uint64_t a = 0xC96C'5795'D787'0F42;
  const uint64_t b = 0x9E37'79B9'7F4A'7C15;
  const uint64x2_t p = vreinterpretq_u64_p128(vmull_p64(a, b));
  const Product got{vgetq_lane_u64(p, 0), vgetq_lane_u64(p, 1)};
  EXPECT_EQ(got, carryless_multiply(a, b));
}

}  // namespace
}  // namespace gstack::isa
