#pragma once

// Block-level kernels behind NEA and NIA. Internal to crypto/ and its tests.

#include <cstddef>
#include <cstdint>
#include <span>

#include "common/rt/rt_path.h"

namespace gstack::arch {
struct CpuFeatures;  // arch.h would bring its inline functions into the kernel files
}

namespace gstack::crypto::detail {

inline constexpr size_t kAesBlock = 16;
inline constexpr size_t kAesRoundKeysSize = 11 * kAesBlock;  // AES-128, FIPS 197 byte order

// AES-CBC-MAC input: [first] || body || (last ^ subkey). The padded blocks live here, the body
// stays in the caller's buffer. No key material is stored in the job.
struct CbcMacJob {
  alignas(16) uint8_t first[kAesBlock];
  alignas(16) uint8_t last[kAesBlock];
  const uint8_t* subkey;
  const uint8_t* body;
  size_t body_blocks;
  bool has_first;
};

struct AesKernels {
  const char* name;
  void (*expand_key)(const uint8_t* key, uint8_t* round_keys) noexcept;
  void (*encrypt_block)(const uint8_t* round_keys, const uint8_t* in, uint8_t* out) noexcept;
  // Counter block: nonce || 64-bit block number from 0, both big-endian.
  void (*ctr_xor)(const uint8_t* round_keys, uint64_t nonce, uint8_t* data, size_t size) noexcept;
  // First 32 bits of the CBC-MAC.
  uint32_t (*cbc_mac)(const uint8_t* round_keys, const CbcMacJob& job) noexcept;
  void (*cbc_mac4)(const uint8_t* round_keys, const CbcMacJob* jobs, uint32_t* macs) noexcept;
};

struct Snow3gKernels {
  const char* name;
  // key: 16 bytes K3 || K2 || K1 || K0; iv: IV0..IV3.
  void (*xor_keystream)(const uint8_t* key, const uint32_t* iv, uint8_t* data,
                        size_t size) noexcept;
  // For each big-endian 64-bit word m: eval = (eval ^ m) * p in GF(2^64), x^64 + x^4 + x^3 + x + 1.
  uint64_t (*gf64_eval)(uint64_t eval, uint64_t p, const uint8_t* data, size_t words) noexcept;
};

#define GSTACK_CRYPTO_DECLARE_AES_KERNELS                                               \
  void expand_key(const uint8_t* key, uint8_t* round_keys) noexcept;                    \
  GSTACK_RT void encrypt_block(const uint8_t* round_keys, const uint8_t* in,            \
                               uint8_t* out) noexcept;                                  \
  GSTACK_RT void ctr_xor(const uint8_t* round_keys, uint64_t nonce, uint8_t* data,      \
                         size_t size) noexcept;                                         \
  GSTACK_RT uint32_t cbc_mac(const uint8_t* round_keys, const CbcMacJob& job) noexcept; \
  GSTACK_RT void cbc_mac4(const uint8_t* round_keys, const CbcMacJob* jobs, uint32_t* macs) noexcept
#define GSTACK_CRYPTO_DECLARE_SNOW3G_KERNELS                                          \
  GSTACK_RT void xor_keystream(const uint8_t* key, const uint32_t* iv, uint8_t* data, \
                               size_t size) noexcept;                                 \
  GSTACK_RT uint64_t gf64_eval(uint64_t eval, uint64_t p, const uint8_t* data,        \
                               size_t words) noexcept

namespace scalar {
GSTACK_CRYPTO_DECLARE_AES_KERNELS;
GSTACK_CRYPTO_DECLARE_SNOW3G_KERNELS;
}  // namespace scalar
namespace aesni {
GSTACK_CRYPTO_DECLARE_AES_KERNELS;
GSTACK_CRYPTO_DECLARE_SNOW3G_KERNELS;
}  // namespace aesni
namespace vaes {
GSTACK_RT void ctr_xor(const uint8_t* round_keys, uint64_t nonce, uint8_t* data,
                       size_t size) noexcept;
}  // namespace vaes
namespace armce {
GSTACK_CRYPTO_DECLARE_AES_KERNELS;
GSTACK_CRYPTO_DECLARE_SNOW3G_KERNELS;
}  // namespace armce

#undef GSTACK_CRYPTO_DECLARE_AES_KERNELS
#undef GSTACK_CRYPTO_DECLARE_SNOW3G_KERNELS

// The path for a CPU; stops the process if it has none. The scalar kernels look the key up in
// tables, which the cache reveals to other programs on the machine: never chosen by themselves.
struct KernelChoice {
  const AesKernels* aes;
  const Snow3gKernels* snow3g;
};
KernelChoice choose_kernels(const arch::CpuFeatures& cpu, bool scalar) noexcept;

// The path of this process, fixed before main().
const AesKernels& aes_kernels() noexcept;
const Snow3gKernels& snow3g_kernels() noexcept;

// Every path that this build contains and this CPU runs, scalar first. For tests and benchmarks.
std::span<const AesKernels* const> runnable_aes_kernels() noexcept;
std::span<const Snow3gKernels* const> runnable_snow3g_kernels() noexcept;

}  // namespace gstack::crypto::detail
