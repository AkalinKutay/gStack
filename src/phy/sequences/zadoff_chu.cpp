#include "phy/sequences/zadoff_chu.h"

#include <cmath>
#include <complex>
#include <numbers>

namespace gstack::phy {
namespace {

// exp(j 2 pi k / n)
std::complex<double> root_of_unity(uint64_t k, uint64_t n) noexcept {
  // Reduced first: the argument of the sine stays small and exact.
  const double angle = 2 * std::numbers::pi * static_cast<double>(k % n) / static_cast<double>(n);
  return {std::cos(angle), std::sin(angle)};
}

// i (i + 1) / 2, so that x_u(i) = exp(-j 2 pi u triangle(i) / length).
constexpr uint64_t triangle(uint64_t i) noexcept { return i * (i + 1) / 2; }

}  // namespace

cf32 zadoff_chu(uint32_t root, uint32_t i, uint32_t length) noexcept {
  return cf32(std::conj(root_of_unity(root * triangle(i), length)));
}

std::array<cf32, kPrachLength> prach_sequence(PrachPreamble preamble) noexcept {
  std::array<cf32, kPrachLength> x;
  for (uint32_t n = 0; n < kPrachLength; ++n) {
    x[n] = zadoff_chu(preamble.root, (n + preamble.cyclic_shift) % kPrachLength, kPrachLength);
  }
  return x;
}

// With T(i) = triangle(i): T(m + a) = T(m) + T(a) + m a, so for n = u a
//   u T(m) + m n = u T(m + a) - u T(a)  (mod 139).
// The sum over m of the DFT is therefore y(0) exp(j 2 pi u T(a) / 139). A cyclic shift by C_v adds
// the factor exp(j 2 pi n C_v / 139).
std::array<cf32, kPrachLength> prach_spectrum(PrachPreamble preamble) noexcept {
  const uint64_t u = preamble.root;
  std::complex<double> y0;
  for (uint64_t m = 0; m < kPrachLength; ++m) {
    y0 += std::conj(root_of_unity(u * triangle(m), kPrachLength));
  }
  std::array<cf32, kPrachLength> y;
  for (uint64_t a = 0; a < kPrachLength; ++a) {  // n runs through all values: 139 is prime
    const uint64_t n = u * a % kPrachLength;
    y[n] = cf32(y0 * root_of_unity(u * triangle(a) + n * preamble.cyclic_shift, kPrachLength));
  }
  return y;
}

}  // namespace gstack::phy
