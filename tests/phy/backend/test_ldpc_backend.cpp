// The rows for LdpcDecoder of docs/phy.md 8.2 for CpuLdpcDecoder. The environment variable
// GSTACK_SIMD chooses its kernels, and CMakeLists.txt says which ones that must be.

#include <gtest/gtest.h>

#include <cstdlib>
#include <string>
#include <string_view>

#include "common/arch/arch.h"
#include "tests/phy/backend/ldpc_checks.h"
#include "tests/phy/backend/ldpc_cpu_backend.h"

namespace gstack::phy::backend {
namespace {

const auto check_name = [](const auto& info) { return std::string(info.param.name); };

class LdpcBackend : public testing::TestWithParam<LdpcCheck> {};
INSTANTIATE_TEST_SUITE_P(Phy, LdpcBackend, testing::ValuesIn(ldpc_checks()), check_name);

TEST_P(LdpcBackend, Keeps) { GetParam().run(cpu_ldpc_factory()); }

// All of the above could pass with other kernels than those that are meant.
TEST(LdpcBackendKernels, AreThoseOfTheMachine) {
  const char* const simd = std::getenv("GSTACK_SIMD");  // NOLINT(concurrency-mt-unsafe)
  const arch::CpuFeatures& cpu = arch::cpu_features();
  std::string_view expected = "scalar";
  if (simd == nullptr || std::string_view(simd) != "scalar") {
    if (cpu.avx2) {
      expected = "avx2";
    } else if (cpu.neon && GSTACK_LDPC_HAS_NEON != 0) {
      expected = "neon";
    }
  }
  EXPECT_EQ(cpu_ldpc_kernels(), expected);
}

}  // namespace
}  // namespace gstack::phy::backend
