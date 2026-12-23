#include <gtest/gtest.h>

#include "common/arch/arch.h"
#include "common/simd/neon.h"
#include "tests/common/base/isa.h"

#if !defined(__ARM_NEON) || !defined(__ARM_FEATURE_ATOMICS) || !defined(__ARM_FEATURE_QRDMX)
#error "the armv8.2-a baseline is not active"
#endif
#if defined(__ARM_FEATURE_AES) || defined(__ARM_FEATURE_CRYPTO)
#error "an extension flag leaks into the NEON kernels"
#endif

namespace gstack::isa {
namespace {

TEST(IsaNeon, ComplexProducts) {
  const float32x4x2_t a = vld2q_f32(reinterpret_cast<const float*>(kA.data()));
  const float32x4x2_t b = vld2q_f32(reinterpret_cast<const float*>(kB.data()));
  std::array<cf32, 4> out{};
  vst2q_f32(reinterpret_cast<float*>(out.data()), simd::cmul(a, b));
  EXPECT_LT(relative_error(out, false), 2e-7);
  vst2q_f32(reinterpret_cast<float*>(out.data()), simd::cmul_conj(a, b));
  EXPECT_LT(relative_error(out, true), 2e-7);
}

TEST(IsaNeon, HorizontalSums) {
  const std::array<float, 8> in = {1, 2, 4, 8, 16, 32, 64, 128};
  EXPECT_EQ(simd::hsum_f32(vld1q_f32(in.data())), 15.0F);
  std::array<float, 2> c{};
  vst1_f32(c.data(), simd::hsum_cf32(vld2q_f32(in.data())));
  EXPECT_EQ(c[0], 85.0F);   // 1 + 4 + 16 + 64
  EXPECT_EQ(c[1], 170.0F);  // 2 + 8 + 32 + 128
  EXPECT_EQ(simd::hsum_s32(vld1q_s32(kWide32.data())), sum(std::span(kWide32).first<4>()));
}

TEST(IsaNeon, SaturatingPack) {
  std::array<int16_t, 16> narrow16{};
  for (size_t i = 0; i < 16; i += 8) {
    vst1q_s16(&narrow16[i],
              simd::pack_sat_s32_s16(vld1q_s32(&kWide32[i]), vld1q_s32(&kWide32[i + 4])));
  }
  EXPECT_EQ(narrow16, saturate(kWide32));
  std::array<int8_t, 32> narrow8{};
  for (size_t i = 0; i < 32; i += 16) {
    vst1q_s8(&narrow8[i],
             simd::pack_sat_s16_s8(vld1q_s16(&kWide16[i]), vld1q_s16(&kWide16[i + 8])));
  }
  EXPECT_EQ(narrow8, saturate(kWide16));
}

TEST(IsaNeon, FeaturesAreArm) {
  const arch::CpuFeatures& f = arch::cpu_features();
  EXPECT_TRUE(f.neon);
  EXPECT_FALSE(f.avx2 || f.vnni || f.gfni || f.aesni || f.vaes || f.vpclmul);
}

}  // namespace
}  // namespace gstack::isa
