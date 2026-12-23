#include "common/simd/cpu.h"

#include <cstdlib>
#include <string_view>

#include "common/types.h"

namespace gstack::simd {
namespace {

arch::CpuFeatures select() noexcept {
  const arch::CpuFeatures& hardware = arch::cpu_features();
  GSTACK_ASSERT(hardware.baseline && "CPU supports the instruction set gStack is compiled for");

  // Called once at startup, before threads that could change the environment.
  const char* env = std::getenv("GSTACK_SIMD");  // NOLINT(concurrency-mt-unsafe)
  const std::string_view mode = env != nullptr ? env : "auto";
  if (mode == "auto") {
    return hardware;
  }
  arch::CpuFeatures limited;
  limited.baseline = true;
  if (mode == "native") {
    limited.avx2 = hardware.avx2;
    limited.neon = hardware.neon;
  } else {
    GSTACK_ASSERT(mode == "scalar" && "GSTACK_SIMD is scalar, native or auto");
  }
  return limited;
}

}  // namespace

const arch::CpuFeatures& cpu() noexcept {
  static const arch::CpuFeatures features = select();
  return features;
}

}  // namespace gstack::simd
