// Decoding of CPUID and the TSC frequency. The bits are numbers here, not the names of cpuid.h:
// Intel SDM Vol. 2A, CPUID; XCR0 bits 1 and 2 are the SSE and AVX state.

#include <gtest/gtest.h>

#include "common/arch/arch.h"

namespace gstack::arch {
namespace {

using detail::CpuidRegisters;

constexpr unsigned kOnes = ~0U;
constexpr CpuidRegisters kEverything{kOnes, kOnes, kOnes, kOnes, kOnes, kOnes};

TEST(Cpuid, EachMissingBitRemovesItsFeatures) {
  constexpr CpuFeatures kFull = detail::decode_cpuid(kEverything);
  ASSERT_TRUE(kFull.baseline && kFull.avx2 && kFull.vnni && kFull.gfni && kFull.aesni &&
              kFull.vaes && kFull.vpclmul);
  ASSERT_FALSE(kFull.neon || kFull.armce);

  CpuFeatures no_vnni = kFull;
  no_vnni.vnni = false;
  CpuFeatures no_gfni = kFull;
  no_gfni.gfni = false;
  CpuFeatures no_vaes = kFull;
  no_vaes.vaes = false;
  CpuFeatures no_vpclmul = kFull;
  no_vpclmul.vpclmul = false;
  CpuFeatures no_aes = no_vaes;
  no_aes.aesni = false;
  no_aes.vpclmul = false;
  const CpuFeatures none;

  const struct {
    const char* name = "";
    unsigned CpuidRegisters::*reg = nullptr;
    unsigned bit = 0;
    CpuFeatures expected;
  } cases[] = {
      {"PCLMULQDQ", &CpuidRegisters::leaf1_ecx, 1, no_aes},
      {"FMA", &CpuidRegisters::leaf1_ecx, 12, none},
      {"MOVBE", &CpuidRegisters::leaf1_ecx, 22, none},
      {"AES", &CpuidRegisters::leaf1_ecx, 25, no_aes},
      {"AVX", &CpuidRegisters::leaf1_ecx, 28, none},
      {"F16C", &CpuidRegisters::leaf1_ecx, 29, none},
      {"BMI1", &CpuidRegisters::leaf7_ebx, 3, none},
      {"AVX2", &CpuidRegisters::leaf7_ebx, 5, none},
      {"BMI2", &CpuidRegisters::leaf7_ebx, 8, none},
      {"GFNI", &CpuidRegisters::leaf7_ecx, 8, no_gfni},
      {"VAES", &CpuidRegisters::leaf7_ecx, 9, no_vaes},
      {"VPCLMULQDQ", &CpuidRegisters::leaf7_ecx, 10, no_vpclmul},
      {"AVX-VNNI", &CpuidRegisters::leaf7_1_eax, 4, no_vnni},
      {"LZCNT", &CpuidRegisters::ext1_ecx, 5, none},
      {"XMM state", &CpuidRegisters::xcr0, 1, none},
      {"YMM state", &CpuidRegisters::xcr0, 2, none},
  };
  for (const auto& c : cases) {
    CpuidRegisters registers = kEverything;
    registers.*c.reg &= ~(1U << c.bit);
    EXPECT_EQ(detail::decode_cpuid(registers), c.expected) << c.name;
  }
}

TEST(Cpuid, TscFrequency) {
  // The values of an i7-1355U: 38.4 MHz crystal, ratio 136/2.
  EXPECT_EQ(detail::tsc_hz(2, 136, 38'400'000), 2'611'200'000U);
  // Any zero makes the leaf useless; the measurement must agree with the frequency in use.
  const auto expected = static_cast<double>(detail::tsc_hz());
  EXPECT_NEAR(static_cast<double>(detail::tsc_hz(2, 136, 0)), expected, expected * 1e-3);
  EXPECT_NEAR(static_cast<double>(detail::tsc_hz(0, 136, 38'400'000)), expected, expected * 1e-3);
  EXPECT_NEAR(static_cast<double>(detail::tsc_hz(2, 0, 38'400'000)), expected, expected * 1e-3);
}

}  // namespace
}  // namespace gstack::arch
