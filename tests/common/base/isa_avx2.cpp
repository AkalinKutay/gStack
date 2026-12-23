#include <gtest/gtest.h>

#include <fstream>
#include <set>
#include <sstream>
#include <string>

#include "common/arch/arch.h"
#include "common/simd/avx2.h"
#include "tests/common/base/isa.h"

#if !defined(__AVX2__) || !defined(__FMA__) || !defined(__BMI__) || !defined(__BMI2__) || \
    !defined(__F16C__) || !defined(__LZCNT__)
#error "the x86-64-v3 baseline is not active"
#endif
#if defined(__AVXVNNI__) || defined(__GFNI__) || defined(__AES__) || defined(__AVX512F__)
#error "an extension flag leaks into the AVX2 kernels"
#endif

namespace gstack::isa {
namespace {

__m256i load(const void* p) { return _mm256_loadu_si256(static_cast<const __m256i*>(p)); }

TEST(IsaAvx2, ComplexProducts) {
  const __m256 a = _mm256_loadu_ps(reinterpret_cast<const float*>(kA.data()));
  const __m256 b = _mm256_loadu_ps(reinterpret_cast<const float*>(kB.data()));
  std::array<cf32, 4> out{};
  _mm256_storeu_ps(reinterpret_cast<float*>(out.data()), simd::cmul(a, b));
  EXPECT_LT(relative_error(out, false), 2e-7);
  _mm256_storeu_ps(reinterpret_cast<float*>(out.data()), simd::cmul_conj(a, b));
  EXPECT_LT(relative_error(out, true), 2e-7);
}

TEST(IsaAvx2, HorizontalSums) {
  const __m256 v = _mm256_setr_ps(1, 2, 4, 8, 16, 32, 64, 128);
  EXPECT_EQ(simd::hsum_f32(v), 255.0F);
  std::array<float, 4> c{};
  _mm_storeu_ps(c.data(), simd::hsum_cf32(v));
  EXPECT_EQ(c[0], 85.0F);   // 1 + 4 + 16 + 64
  EXPECT_EQ(c[1], 170.0F);  // 2 + 8 + 32 + 128
  EXPECT_EQ(simd::hsum_s32(load(kWide32.data())), sum(std::span(kWide32).first<8>()));
}

TEST(IsaAvx2, SaturatingPack) {
  std::array<int16_t, 16> narrow16{};
  _mm256_storeu_si256(reinterpret_cast<__m256i*>(narrow16.data()),
                      simd::pack_sat_s32_s16(load(&kWide32[0]), load(&kWide32[8])));
  EXPECT_EQ(narrow16, saturate(kWide32));
  std::array<int8_t, 32> narrow8{};
  _mm256_storeu_si256(reinterpret_cast<__m256i*>(narrow8.data()),
                      simd::pack_sat_s16_s8(load(&kWide16[0]), load(&kWide16[16])));
  EXPECT_EQ(narrow8, saturate(kWide16));
}

// The kernel decodes CPUID on its own; both must agree.
TEST(IsaAvx2, FeaturesMatchKernel) {
  std::ifstream cpuinfo("/proc/cpuinfo");
  std::string line;
  while (std::getline(cpuinfo, line) && !line.starts_with("flags")) {
  }
  std::istringstream words(line);
  const std::set<std::string> flags{std::istream_iterator<std::string>(words), {}};
  const auto has = [&](const char* name) { return flags.count(name) != 0; };
  const arch::CpuFeatures& f = arch::cpu_features();
  EXPECT_EQ(f.avx2, has("avx2") && has("fma") && has("bmi1") && has("bmi2") && has("f16c") &&
                        has("movbe") && has("abm"));
  EXPECT_EQ(f.vnni, has("avx_vnni"));
  EXPECT_EQ(f.gfni, has("gfni"));
  EXPECT_EQ(f.aesni, has("aes") && has("pclmulqdq"));
  EXPECT_EQ(f.vaes, has("vaes"));
  EXPECT_EQ(f.vpclmul, has("vpclmulqdq"));
  EXPECT_FALSE(f.neon || f.armce);
}

}  // namespace
}  // namespace gstack::isa
