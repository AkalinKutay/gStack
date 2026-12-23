#include "common/crypto/modes.h"

#include <cstring>

#include "common/types.h"

namespace gstack::crypto::detail {
namespace {

uint32_t load_be32(const uint8_t* p) noexcept {
  uint32_t v = 0;
  std::memcpy(&v, p, sizeof(v));
  return __builtin_bswap32(v);
}

uint64_t load_be64(const uint8_t* p) noexcept {
  uint64_t v = 0;
  std::memcpy(&v, p, sizeof(v));
  return __builtin_bswap64(v);
}

void store_be64(uint8_t* p, uint64_t v) noexcept {
  v = __builtin_bswap64(v);
  std::memcpy(p, &v, sizeof(v));
}

// Copies `bits` bits; the unused low bits of the last octet become 0.
void copy_bits(uint8_t* to, const uint8_t* from, uint64_t bits) noexcept {
  if (bits == 0) {  // `from` may be null
    return;
  }
  std::memcpy(to, from, (bits + 7) / 8);
  if (bits % 8 != 0) {
    to[bits / 8] = static_cast<uint8_t>(to[bits / 8] & (0xff00U >> (bits % 8)));
  }
}

// Multiplication by x in GF(2^128): NIST SP 800-38B, 6.1. Without a branch on the key-derived bit.
void double_block(const uint8_t* in, uint8_t* out) noexcept {
  const uint64_t high = load_be64(in);
  const uint64_t low = load_be64(in + 8);
  store_be64(out, (high << 1) | (low >> 63));
  store_be64(out + 8, (low << 1) ^ ((high >> 63) * 0x87));
}

}  // namespace

uint64_t pack_count(uint32_t count, uint8_t bearer, uint8_t dir) noexcept {
  GSTACK_ASSERT(bearer < 32 && dir < 2);
  return (uint64_t{count} << 32) | (uint64_t{bearer} << 27) | (uint64_t{dir} << 26);
}

CmacKey make_cmac_key(const AesKernels& kernels, const Key128& key) noexcept {
  CmacKey cmac;
  static_assert(decltype(cmac.round_keys)::size() == kAesRoundKeysSize);
  kernels.expand_key(key.data(), cmac.round_keys.data());
  SecretBytes<kAesBlock> l;
  kernels.encrypt_block(cmac.round_keys.data(), l.data(), l.data());
  double_block(l.data(), cmac.k1.data());
  double_block(cmac.k1.data(), cmac.k2.data());
  return cmac;
}

CbcMacJob make_cmac_job(const CmacKey& key, uint64_t prefix, const uint8_t* message,
                        uint64_t bits) noexcept {
  constexpr uint64_t kBlockBits = 8 * kAesBlock;
  constexpr uint64_t kPrefixBits = 64;

  CbcMacJob job{};
  uint64_t last_bits = 0;  // bits already in the last block
  if (bits <= kPrefixBits) {
    store_be64(job.last, prefix);
    copy_bits(job.last + 8, message, bits);
    last_bits = kPrefixBits + bits;
  } else {
    job.has_first = true;
    store_be64(job.first, prefix);
    std::memcpy(job.first + 8, message, 8);
    const uint64_t rest = bits - kPrefixBits;
    job.body = message + 8;
    job.body_blocks = (rest - 1) / kBlockBits;
    last_bits = rest - job.body_blocks * kBlockBits;
    copy_bits(job.last, job.body + job.body_blocks * kAesBlock, last_bits);
  }

  job.subkey = key.k1.data();
  if (last_bits < kBlockBits) {
    job.last[last_bits / 8] =
        static_cast<uint8_t>(job.last[last_bits / 8] | (0x80 >> (last_bits % 8)));
    job.subkey = key.k2.data();
  }
  return job;
}

void uea2_xor(const Snow3gKernels& kernels, const Key128& key, uint32_t count, uint8_t bearer,
              uint8_t dir, uint8_t* data, size_t size) noexcept {
  const auto low = static_cast<uint32_t>(pack_count(count, bearer, dir));
  const uint32_t iv[4] = {low, count, low, count};  // Document 1, 3.4
  kernels.xor_keystream(key.data(), iv, data, size);
}

uint32_t uia2(const Snow3gKernels& kernels, const Key128& key, uint32_t count, uint32_t fresh,
              uint8_t dir, const uint8_t* message, uint64_t bits) noexcept {
  GSTACK_ASSERT(dir < 2);
  // Document 1, 4.4
  const uint32_t iv[4] = {fresh ^ (uint32_t{dir} << 15), count ^ (uint32_t{dir} << 31), fresh,
                          count};
  SecretBytes<20> z;  // z1..z5: one-time keys
  kernels.xor_keystream(key.data(), iv, z.data(), z.size());
  const uint64_t p = load_be64(z.data());
  const uint64_t q = load_be64(z.data() + 8);
  const uint32_t otp = load_be32(z.data() + 16);

  // Document 1, 4.5
  const uint64_t words = bits / 64;
  uint64_t eval = kernels.gf64_eval(0, p, message, words);
  if (bits % 64 != 0) {
    uint8_t last[8] = {};
    copy_bits(last, message + 8 * words, bits % 64);
    eval = kernels.gf64_eval(eval, p, last, 1);
  }
  uint8_t length[8];
  store_be64(length, bits);
  eval = kernels.gf64_eval(eval, q, length, 1);
  return static_cast<uint32_t>(eval >> 32) ^ otp;
}

}  // namespace gstack::crypto::detail
