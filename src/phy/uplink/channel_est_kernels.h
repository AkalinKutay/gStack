#pragma once

// Kernels behind ChannelEstimator. Internal to uplink/ and its tests. The paths add up their
// products in different orders: their results agree within the bound of kernels_test.cpp.

#include <array>
#include <complex>
#include <cstddef>
#include <span>

#include "common/types.h"

namespace gstack::phy::detail {

// Subcarriers from one pilot to the next, DM-RS type 1: TS 38.211 V17.11.0 6.4.1.1.3.
inline constexpr size_t kPilotSpacing = 2;
// Coefficients of a filter come in rows whose length is a multiple of this, filled up with zeros.
inline constexpr size_t kRowUnit = 4;
// Middles of a delay spectrum that are compared with each other.
inline constexpr size_t kShifts = 16;

using cf64 = std::complex<double>;

// How the paths make first step^k: eight sequences side by side, each going on with step^8. Double
// precision up to here, because the rounding error of a step adds up over a whole OFDM symbol.
struct PhaseSteps {
  PhaseSteps(cf64 first, cf64 step) noexcept {
    const auto multiply = [](cf64 a, cf64 b) noexcept {  // see cmul() of common/types.h
      return cf64{a.real() * b.real() - a.imag() * b.imag(),
                  a.real() * b.imag() + a.imag() * b.real()};
    };
    for (cf32& phase : start) {
      phase = cf32(first);
      first = multiply(first, step);
    }
    const cf64 step2 = multiply(step, step);
    const cf64 step4 = multiply(step2, step2);
    step8 = cf32(multiply(step4, step4));
  }
  alignas(32) std::array<cf32, 8> start;
  cf32 step8;
};

struct ChannelEstKernels {
  const char* name;
  // out[m] = received[kPilotSpacing m] conj(reference[m])
  void (*match)(const cf32* received, const cf32* reference, cf32* out, size_t n) noexcept;
  // sum[d] += sum over m < n - d of x[m + d] conj(x[m]), for d < n_lags <= n.
  void (*autocorrelate)(const cf32* x, size_t n, size_t n_lags, cf32* sum) noexcept;
  // out[k] = in[k] first step^k, |first| = |step| = 1; in and out are the same or do not overlap.
  void (*rotate)(const cf32* in, cf64 first, cf64 step, cf32* out, size_t n) noexcept;
  // out[k] = in[k] Im(first step^k)^2: a Hann window, if the phase goes from 0 to pi.
  void (*taper)(const cf32* in, cf64 first, cf64 step, cf32* out, size_t n) noexcept;
  // out[i] = sum over j < length of rows[i length + j] in[j]. length: multiple of kRowUnit.
  void (*apply_rows)(const float* rows, size_t length, size_t n_rows, const cf32* in,
                     cf32* out) noexcept;
  // out[2 i + p] = sum over j < length of rows[p length + j] in[i + j], for i < n and p = 0, 1.
  void (*slide_two_rows)(const float* rows, size_t length, const cf32* in, cf32* out,
                         size_t n) noexcept;
  // sum[i] = sum over d < n of Re(x[d]) table[2 d][i] + Im(x[d]) table[2 d + 1][i], for
  // i < kShifts; table[r] begins at table + kShifts r.
  void (*project)(const cf32* x, const float* table, size_t n, float* sum) noexcept;
  // Sum over m < n of |a[m] - b[kPilotSpacing m]|^2.
  float (*distance)(const cf32* a, const cf32* b, size_t n) noexcept;
  // Sum over k < n of a[k] conj(b[k]).
  cf32 (*dot)(const cf32* a, const cf32* b, size_t n) noexcept;
};

namespace scalar {
extern const ChannelEstKernels kChannelEst;
}  // namespace scalar
namespace avx2 {
extern const ChannelEstKernels kChannelEst;
}  // namespace avx2

// Every path that this build contains and this process may use, scalar first.
std::span<const ChannelEstKernels* const> runnable_channel_est_kernels() noexcept;
// The path of ChannelEstimator: the last one.
const ChannelEstKernels& channel_est_kernels() noexcept;

}  // namespace gstack::phy::detail
