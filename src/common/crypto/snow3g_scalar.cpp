#include <bit>
#include <cstring>

#include "common/crypto/kernels.h"
#include "common/crypto/snow3g_core.h"

namespace gstack::crypto::detail::scalar {
namespace {

struct SBoxes {
  static uint32_t s1(uint32_t w) noexcept { return mix(kRijndaelMix, w); }
  static uint32_t s2(uint32_t w) noexcept { return mix(kSqMix, w); }

 private:
  static uint32_t mix(const WordTable& table, uint32_t w) noexcept {
    return table.v[w & 0xff] ^ std::rotl(table.v[(w >> 8) & 0xff], 8) ^
           std::rotl(table.v[(w >> 16) & 0xff], 16) ^ std::rotl(table.v[w >> 24], 24);
  }
};

// Multiplies by p four bits at a time.
class Gf64Multiplier {
 public:
  explicit Gf64Multiplier(uint64_t p) noexcept {
    multiples_[1] = p;
    for (size_t i = 2; i < 16; i += 2) {
      const uint64_t half = multiples_[i / 2];
      multiples_[i] = (half << 1) ^ ((half >> 63) * kPoly);
      multiples_[i + 1] = multiples_[i] ^ p;
    }
  }
  Gf64Multiplier(const Gf64Multiplier&) = delete;
  Gf64Multiplier& operator=(const Gf64Multiplier&) = delete;
  ~Gf64Multiplier() { secure_zero(this, sizeof(*this)); }

  uint64_t multiply(uint64_t v) const noexcept {
    uint64_t product = 0;
    for (int shift = 60; shift >= 0; shift -= 4) {
      const uint64_t carry = product >> 60;
      // carry * (x^4 + x^3 + x + 1), without carries between the bits
      const uint64_t folded = carry ^ (carry << 1) ^ (carry << 3) ^ (carry << 4);
      product = (product << 4) ^ folded ^ multiples_[(v >> shift) & 0xf];
    }
    return product;
  }

 private:
  static constexpr uint64_t kPoly = 0x1b;
  uint64_t multiples_[16] = {};
};

}  // namespace

void xor_keystream(const uint8_t* key, const uint32_t* iv, uint8_t* data, size_t size) noexcept {
  Snow3g<SBoxes>(key, iv).xor_keystream(data, size);
}

uint64_t gf64_eval(uint64_t eval, uint64_t p, const uint8_t* data, size_t words) noexcept {
  const Gf64Multiplier multiplier(p);
  for (size_t i = 0; i < words; ++i) {
    uint64_t m = 0;
    std::memcpy(&m, data + 8 * i, sizeof(m));
    eval = multiplier.multiply(eval ^ __builtin_bswap64(m));
  }
  return eval;
}

}  // namespace gstack::crypto::detail::scalar
