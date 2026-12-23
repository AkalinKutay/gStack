#include "phy/crc/crc.h"

#include "common/arch/arch.h"
#include "common/simd/cpu.h"
#include "phy/crc/kernels.h"

namespace gstack::phy {
namespace detail {
namespace {

// D^n mod P with P = generator * D^(32 - length).
constexpr uint32_t power(CrcType type, uint32_t n) noexcept {
  const uint32_t pad = 32U - crc_length(type);
  return crc_shift(type, 1, n - pad) << pad;
}

constexpr CrcConstants make_constants(CrcType type) noexcept {
  CrcConstants c{};
  const auto set_fold = [type](uint64_t(&fold)[2], uint32_t n) noexcept {
    fold[0] = power(type, n);
    fold[1] = power(type, n + 64);
  };
  set_fold(c.fold_1024, 1024);
  set_fold(c.fold_256, 256);
  set_fold(c.fold_128, 128);
  c.reduce[0] = power(type, 64);
  c.reduce[1] = power(type, 96);

  const uint64_t polynomial = uint64_t{1} << 32 | power(type, 32);
  // Long division of D^64: the rest stays below D^32 after every step.
  uint64_t quotient = 0;
  uint64_t rest = 1;
  for (int i = 0; i < 64; ++i) {
    rest <<= 1;
    const uint64_t bit = rest >> 32;
    rest ^= bit * polynomial;
    quotient = quotient << 1 | bit;
  }
  c.barrett[0] = polynomial;
  c.barrett[1] = quotient;

  for (uint32_t bit = 0; bit < 8; ++bit) {
    const uint32_t step = uint32_t{1} << bit;
    const uint32_t remainder = power(type, 32 + bit);
    for (uint32_t i = 0; i < step; ++i) {
      c.table[step + i] = c.table[i] ^ remainder;
    }
  }
  return c;
}

constexpr CrcConstants kConstants[kCrcTypeCount] = {
    make_constants(CrcType::Crc24A), make_constants(CrcType::Crc24B),
    make_constants(CrcType::Crc24C), make_constants(CrcType::Crc16),
    make_constants(CrcType::Crc11),  make_constants(CrcType::Crc6),
};

struct KernelList {
  std::array<const CrcKernels*, 2> table{};
  size_t size = 0;

  void add(const CrcKernels& kernels) noexcept { table[size++] = &kernels; }
};

constexpr CrcKernels kScalar{"scalar", scalar::remainder};
#if GSTACK_HAVE_VPCLMUL
constexpr CrcKernels kVpclmul{"vpclmul", vpclmul::remainder};
#endif
#if GSTACK_HAVE_ARMCE
constexpr CrcKernels kArmce{"armce", armce::remainder};
#endif

const KernelList& runnable() noexcept {
  static const KernelList list = [] {
    KernelList kernels;
    kernels.add(kScalar);
#if GSTACK_HAVE_VPCLMUL
    if (simd::cpu().vpclmul) {
      kernels.add(kVpclmul);
    }
#endif
#if GSTACK_HAVE_ARMCE
    if (simd::cpu().armce) {
      kernels.add(kArmce);
    }
#endif
    return kernels;
  }();
  return list;
}

// The first call on a real-time thread must not read the environment.
[[maybe_unused]] const CrcKernels& at_startup = crc_kernels();

}  // namespace

const CrcKernels& crc_kernels() noexcept {
  static const CrcKernels& chosen = *runnable().table[runnable().size - 1];
  return chosen;
}

const CrcConstants& crc_constants(CrcType type) noexcept {
  return kConstants[static_cast<size_t>(type)];
}

uint32_t crc(const CrcKernels& kernels, CrcType type, const uint8_t* bits, size_t n_bits) noexcept {
  const CrcConstants& constants = crc_constants(type);
  uint32_t value = kernels.remainder(constants, bits, n_bits / 8);
  if (const uint32_t rest = n_bits % 8; rest != 0) {
    const uint32_t last = uint32_t{bits[n_bits / 8]} >> (8 - rest);
    value = value << rest ^ constants.table[value >> (32 - rest) ^ last];
  }
  return value >> (32 - crc_length(type));
}

std::span<const CrcKernels* const> runnable_crc_kernels() noexcept {
  return std::span(runnable().table).first(runnable().size);
}

}  // namespace detail

uint32_t crc(CrcType type, const uint8_t* bits, size_t n_bits) noexcept {
  return detail::crc(detail::crc_kernels(), type, bits, n_bits);
}

}  // namespace gstack::phy
