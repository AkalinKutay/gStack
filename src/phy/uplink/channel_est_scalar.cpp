#include "phy/uplink/channel_est_kernels.h"

namespace gstack::phy::detail::scalar {
namespace {

void match(const cf32* received, const cf32* reference, cf32* out, size_t n) noexcept {
  for (size_t m = 0; m < n; ++m) {
    out[m] = cmul_conj(received[kPilotSpacing * m], reference[m]);
  }
}

cf32 dot(const cf32* a, const cf32* b, size_t n) noexcept {
  float re = 0;
  float im = 0;
  for (size_t k = 0; k < n; ++k) {
    const cf32 product = cmul_conj(a[k], b[k]);
    re += product.real();
    im += product.imag();
  }
  return {re, im};
}

void autocorrelate(const cf32* x, size_t n, size_t n_lags, cf32* sum) noexcept {
  for (size_t d = 0; d < n_lags; ++d) {
    sum[d] += dot(x + d, x, n - d);
  }
}

void rotate(const cf32* in, cf64 first, cf64 step, cf32* out, size_t n) noexcept {
  PhaseSteps phases(first, step);
  for (size_t k = 0; k < n; ++k) {
    cf32& phase = phases.start[k % phases.start.size()];
    out[k] = cmul(in[k], phase);
    phase = cmul(phase, phases.step8);
  }
}

void taper(const cf32* in, cf64 first, cf64 step, cf32* out, size_t n) noexcept {
  PhaseSteps phases(first, step);
  for (size_t k = 0; k < n; ++k) {
    cf32& phase = phases.start[k % phases.start.size()];
    out[k] = in[k] * (phase.imag() * phase.imag());
    phase = cmul(phase, phases.step8);
  }
}

cf32 apply_row(const float* row, size_t length, const cf32* in) noexcept {
  float re = 0;
  float im = 0;
  for (size_t j = 0; j < length; ++j) {
    re += row[j] * in[j].real();
    im += row[j] * in[j].imag();
  }
  return {re, im};
}

void apply_rows(const float* rows, size_t length, size_t n_rows, const cf32* in,
                cf32* out) noexcept {
  for (size_t i = 0; i < n_rows; ++i) {
    out[i] = apply_row(rows + i * length, length, in);
  }
}

void slide_two_rows(const float* rows, size_t length, const cf32* in, cf32* out,
                    size_t n) noexcept {
  for (size_t i = 0; i < n; ++i) {
    out[2 * i] = apply_row(rows, length, in + i);
    out[2 * i + 1] = apply_row(rows + length, length, in + i);
  }
}

void project(const cf32* x, const float* table, size_t n, float* sum) noexcept {
  for (size_t i = 0; i < kShifts; ++i) {
    sum[i] = 0;
  }
  for (size_t d = 0; d < n; ++d, table += 2 * kShifts) {
    for (size_t i = 0; i < kShifts; ++i) {
      sum[i] += x[d].real() * table[i] + x[d].imag() * table[kShifts + i];
    }
  }
}

float distance(const cf32* a, const cf32* b, size_t n) noexcept {
  float sum = 0;
  for (size_t m = 0; m < n; ++m) {
    const cf32 difference = a[m] - b[kPilotSpacing * m];
    sum += difference.real() * difference.real() + difference.imag() * difference.imag();
  }
  return sum;
}

}  // namespace

constexpr ChannelEstKernels kChannelEst{"scalar",   match,          autocorrelate, rotate,   taper,
                                        apply_rows, slide_two_rows, project,       distance, dot};

}  // namespace gstack::phy::detail::scalar
