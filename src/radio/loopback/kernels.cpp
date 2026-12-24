#include "radio/loopback/kernels.h"

#include "common/simd/cpu.h"

namespace gstack::radio {
namespace {

const ChannelKernels& chosen() noexcept {
#if GSTACK_HAVE_AVX2
  if (simd::cpu().avx2) return channel_kernels_avx2;
#endif
  return channel_kernels_scalar;
}

}  // namespace

const ChannelKernels& channel_kernels() noexcept {
  static const ChannelKernels& table = chosen();
  return table;
}

}  // namespace gstack::radio
