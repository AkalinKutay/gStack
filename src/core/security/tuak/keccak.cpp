#include "core/security/tuak/keccak.h"

#include <bit>
#include <cstddef>

#include "common/crypto/secret.h"

namespace gstack::core::security {

namespace {

constexpr size_t kRounds = 24;

// TS 35.231 Annex C: (t + 1)(t + 2) / 2 mod 64 for lane 5y + x
constexpr std::array<int, 25> kRotation = {0,  1,  62, 28, 27, 36, 44, 6,  55, 20, 3,  10, 43,
                                           25, 39, 41, 45, 15, 21, 8,  18, 2,  61, 56, 14};

// TS 35.231 Annex C: bit 2^j - 1 of RC[ir] is rc[j + 7 ir], and rc[t] is the constant term of
// x^t mod x^8 + x^6 + x^5 + x^4 + 1.
constexpr std::array<uint64_t, kRounds> make_round_constants() {
  std::array<uint64_t, kRounds> constants{};
  unsigned power = 1;
  for (uint64_t& constant : constants) {
    for (unsigned j = 0; j < 7; ++j) {
      constant |= uint64_t{power & 1} << ((1U << j) - 1);
      power <<= 1;
      if ((power & 0x100) != 0) {
        power ^= 0x171;
      }
    }
  }
  return constants;
}
constexpr std::array<uint64_t, kRounds> kRoundConstants = make_round_constants();

}  // namespace

void keccak_f1600(KeccakState& a) noexcept {
  std::array<uint64_t, 5> parity;  // NOLINT(cppcoreguidelines-pro-type-member-init)
  KeccakState b;                   // NOLINT(cppcoreguidelines-pro-type-member-init)
  for (const uint64_t round_constant : kRoundConstants) {
    for (size_t x = 0; x < 5; ++x) {
      parity[x] = a[x] ^ a[x + 5] ^ a[x + 10] ^ a[x + 15] ^ a[x + 20];
    }
    // theta, rho and pi: a[x][y] moves to column y, row 2x + 3y
    for (size_t x = 0; x < 5; ++x) {
      const uint64_t theta = parity[(x + 4) % 5] ^ std::rotl(parity[(x + 1) % 5], 1);
      for (size_t y = 0; y < 5; ++y) {
        b[y + 5 * ((2 * x + 3 * y) % 5)] = std::rotl(a[x + 5 * y] ^ theta, kRotation[x + 5 * y]);
      }
    }
    // chi
    for (size_t row = 0; row < 25; row += 5) {
      for (size_t x = 0; x < 5; ++x) {
        a[row + x] = b[row + x] ^ (~b[row + (x + 1) % 5] & b[row + (x + 2) % 5]);
      }
    }
    // iota
    a[0] ^= round_constant;
  }
  crypto::secure_zero(b.data(), sizeof(b));
  crypto::secure_zero(parity.data(), sizeof(parity));
}

}  // namespace gstack::core::security
