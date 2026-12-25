#pragma once

// Kernels behind PucchReceiver. Internal to uplink/ and its tests.
//
// Every path does the same operations in the same order, fused where the definition says fma: the
// results are equal bit by bit, and with them every decision of the receiver.

#include <cstddef>
#include <span>

#include "common/types.h"

namespace gstack::phy::detail {

// Outputs of combine() come in multiples of this.
inline constexpr size_t kPucchRowUnit = 4;

struct PucchKernels {
  const char* name;
  // One resource block against all cyclic shifts of a sequence: out[m] = sum over k < 12 of
  // received[k] conj(sequence[k]) exp(-j 2 pi k m / 12), m < 12.
  void (*correlate)(const cf32* received, const cf32* sequence, cf32* out) noexcept;
  // DM-RS of format 2: out[m] = received[3 m + 1] conj(reference[m]), m < 4 n_rb.
  void (*match_pilots)(const cf32* received, const cf32* reference, cf32* out,
                       size_t n_rb) noexcept;
  // out[j] = sum over i < n_in of matrix[i n_out + j] in[i], j < n_out, by fma from i = 0 on.
  // n_out: multiple of kPucchRowUnit. in and out do not overlap.
  void (*combine)(const float* matrix, const cf32* in, size_t n_in, cf32* out,
                  size_t n_out) noexcept;
  // Data of format 2: sum[j] += received[k_j] conj(channel[j]), j < 8 n_rb, k_j: the subcarriers
  // without DM-RS, k mod 3 != 1, in ascending order.
  void (*add_matched_data)(const cf32* received, const cf32* channel, cf32* sum,
                           size_t n_rb) noexcept;
  // out[k] = in[k] first step^k, k < n, |first| = |step| = 1; n: multiple of 4. The phases for
  // k mod 4 = 0 to 3 go on side by side with step^4. in and out are the same or do not overlap.
  void (*rotate)(const cf32* in, cf32 first, cf32 step, cf32* out, size_t n) noexcept;
  // out[k] = a[k] b[k], k < n; n: multiple of 4. out does not overlap a and b.
  void (*multiply)(const cf32* a, const cf32* b, cf32* out, size_t n) noexcept;
  // Sum over m < n of |x[m]|^2; n: multiple of 4. Eight sums side by side, one for each of the
  // floats, added up as by simd::hsum_f32().
  float (*energy)(const cf32* x, size_t n) noexcept;
  // Sum over m < n - distance of x[m + distance] conj(x[m]), distance >= 1. Four sums side by side
  // as long as there are four products left, the others one after the other on top of their total.
  cf32 (*autocorrelate)(const cf32* x, size_t n, size_t distance) noexcept;
};

// exp(-j 2 pi k m / 12) at [k][m], and the same times j.
struct ShiftPhases {
  alignas(32) cf32 value[12][12];
  alignas(32) cf32 times_j[12][12];
};
extern const ShiftPhases kShiftPhases;

namespace scalar {
extern const PucchKernels kPucch;
}  // namespace scalar
namespace avx2 {
extern const PucchKernels kPucch;
}  // namespace avx2

// Every path that this build contains and this process may use, scalar first. For tests and
// benchmarks.
std::span<const PucchKernels* const> runnable_pucch_kernels() noexcept;
// The path of PucchReceiver: the last one.
const PucchKernels& pucch_kernels() noexcept;

}  // namespace gstack::phy::detail
