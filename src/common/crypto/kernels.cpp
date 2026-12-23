#include "common/crypto/kernels.h"

#include <array>

#include "common/arch/arch.h"
#include "common/simd/cpu.h"
#include "common/types.h"

namespace gstack::crypto::detail {
namespace {

constexpr AesKernels kAesScalar{"scalar",        scalar::expand_key, scalar::encrypt_block,
                                scalar::ctr_xor, scalar::cbc_mac,    scalar::cbc_mac4};
constexpr Snow3gKernels kSnow3gScalar{"scalar", scalar::xor_keystream, scalar::gf64_eval};

#if GSTACK_HAVE_AESNI
constexpr AesKernels kAesAesni{"aesni",        aesni::expand_key, aesni::encrypt_block,
                               aesni::ctr_xor, aesni::cbc_mac,    aesni::cbc_mac4};
constexpr Snow3gKernels kSnow3gAesni{"aesni", aesni::xor_keystream, aesni::gf64_eval};
#endif

#if GSTACK_HAVE_VAES
// CBC-MAC is bound by the latency of its chains, which wider registers do not shorten.
constexpr AesKernels kAesVaes{"vaes",        aesni::expand_key, aesni::encrypt_block,
                              vaes::ctr_xor, aesni::cbc_mac,    aesni::cbc_mac4};
#endif

#if GSTACK_HAVE_ARMCE
constexpr AesKernels kAesArmce{"armce",        armce::expand_key, armce::encrypt_block,
                               armce::ctr_xor, armce::cbc_mac,    armce::cbc_mac4};
constexpr Snow3gKernels kSnow3gArmce{"armce", armce::xor_keystream, armce::gf64_eval};
#endif

// GSTACK_SIMD=scalar: the only mode that hides the baseline extension of the architecture.
bool scalar_requested() noexcept { return !simd::cpu().avx2 && !simd::cpu().neon; }

const KernelChoice& chosen() noexcept {
  static const KernelChoice choice = choose_kernels(arch::cpu_features(), scalar_requested());
  return choice;
}

// Runs before main(): a CPU without AES must stop the process at its start, not at the first key.
[[maybe_unused]] const KernelChoice& at_startup = chosen();

template <class Kernels>
struct KernelList {
  std::array<const Kernels*, 3> table{};
  size_t size = 0;

  void add(const Kernels& kernels) noexcept { table[size++] = &kernels; }
};

}  // namespace

KernelChoice choose_kernels([[maybe_unused]] const arch::CpuFeatures& cpu, bool scalar) noexcept {
  if (scalar) {
    return {&kAesScalar, &kSnow3gScalar};
  }
#if GSTACK_HAVE_VAES
  if (cpu.aesni && cpu.vaes) {
    return {&kAesVaes, &kSnow3gAesni};
  }
#endif
#if GSTACK_HAVE_AESNI
  if (cpu.aesni) {
    return {&kAesAesni, &kSnow3gAesni};
  }
#endif
#if GSTACK_HAVE_ARMCE
  if (cpu.armce) {
    return {&kAesArmce, &kSnow3gArmce};
  }
#endif
  fatal(__FILE__, __LINE__,
        "this CPU has no AES and carry-less multiplication instructions; the table look-ups that "
        "would replace them leak the key and are for tests only (GSTACK_SIMD=scalar)");
}

const AesKernels& aes_kernels() noexcept { return *chosen().aes; }

const Snow3gKernels& snow3g_kernels() noexcept { return *chosen().snow3g; }

std::span<const AesKernels* const> runnable_aes_kernels() noexcept {
  static const KernelList<AesKernels> list = [] {
    KernelList<AesKernels> runnable;
    runnable.add(kAesScalar);
#if GSTACK_HAVE_AESNI
    if (!scalar_requested()) {
      runnable.add(kAesAesni);
    }
#endif
    if (&aes_kernels() != runnable.table[runnable.size - 1]) {
      runnable.add(aes_kernels());
    }
    return runnable;
  }();
  return std::span(list.table).first(list.size);
}

std::span<const Snow3gKernels* const> runnable_snow3g_kernels() noexcept {
  static const KernelList<Snow3gKernels> list = [] {
    KernelList<Snow3gKernels> runnable;
    runnable.add(kSnow3gScalar);
    if (!scalar_requested()) {
      runnable.add(snow3g_kernels());
    }
    return runnable;
  }();
  return std::span(list.table).first(list.size);
}

}  // namespace gstack::crypto::detail
