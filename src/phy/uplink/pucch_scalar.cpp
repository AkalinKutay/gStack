#include <cmath>

#include "phy/uplink/pucch_kernels.h"

namespace gstack::phy::detail::scalar {
namespace {

// a conj(b), rounded as by the vector instructions.
cf32 matched(cf32 a, cf32 b) noexcept {
  return {std::fma(a.real(), b.real(), a.imag() * b.imag()),
          std::fma(a.imag(), b.real(), -(a.real() * b.imag()))};
}

// a b, in the same way.
cf32 product(cf32 a, cf32 b) noexcept {
  return {std::fma(a.real(), b.real(), -(a.imag() * b.imag())),
          std::fma(a.real(), b.imag(), a.imag() * b.real())};
}

void correlate(const cf32* received, const cf32* sequence, cf32* out) noexcept {
  float re[12] = {};
  float im[12] = {};
  for (size_t k = 0; k < 12; ++k) {
    const cf32 x = matched(received[k], sequence[k]);
    for (size_t m = 0; m < 12; ++m) {
      const cf32 phase = kShiftPhases.value[k][m];
      const cf32 turned = kShiftPhases.times_j[k][m];
      re[m] = std::fma(x.imag(), turned.real(), std::fma(x.real(), phase.real(), re[m]));
      im[m] = std::fma(x.imag(), turned.imag(), std::fma(x.real(), phase.imag(), im[m]));
    }
  }
  for (size_t m = 0; m < 12; ++m) {
    out[m] = {re[m], im[m]};
  }
}

void match_pilots(const cf32* received, const cf32* reference, cf32* out, size_t n_rb) noexcept {
  for (size_t m = 0; m < 4 * n_rb; ++m) {
    out[m] = matched(received[3 * m + 1], reference[m]);
  }
}

void combine(const float* matrix, const cf32* in, size_t n_in, cf32* out, size_t n_out) noexcept {
  for (size_t j = 0; j < n_out; ++j) {
    float re = 0;
    float im = 0;
    for (size_t i = 0; i < n_in; ++i) {
      const float weight = matrix[i * n_out + j];
      re = std::fma(weight, in[i].real(), re);
      im = std::fma(weight, in[i].imag(), im);
    }
    out[j] = {re, im};
  }
}

void add_matched_data(const cf32* received, const cf32* channel, cf32* sum, size_t n_rb) noexcept {
  for (size_t j = 0; j < 8 * n_rb; ++j) {
    // 0, 2, 3, 5, 6, 8, 9, 11, ...
    sum[j] += matched(received[(3 * j + 1) / 2], channel[j]);
  }
}

void rotate(const cf32* in, cf32 first, cf32 step, cf32* out, size_t n) noexcept {
  const cf32 step2 = product(step, step);
  const cf32 step4 = product(step2, step2);
  cf32 phase[4] = {first, product(first, step), product(first, step2),
                   product(first, product(step2, step))};
  for (size_t k = 0; k < n; k += 4) {
    for (size_t i = 0; i < 4; ++i) {
      out[k + i] = product(in[k + i], phase[i]);
      phase[i] = product(phase[i], step4);
    }
  }
}

void multiply(const cf32* a, const cf32* b, cf32* out, size_t n) noexcept {
  for (size_t k = 0; k < n; ++k) {
    out[k] = product(a[k], b[k]);
  }
}

float energy(const cf32* x, size_t n) noexcept {
  float sum[8] = {};
  for (size_t m = 0; m < n; m += 4) {
    for (size_t i = 0; i < 4; ++i) {
      const cf32 value = x[m + i];
      sum[2 * i] = std::fma(value.real(), value.real(), sum[2 * i]);
      sum[2 * i + 1] = std::fma(value.imag(), value.imag(), sum[2 * i + 1]);
    }
  }
  return ((sum[0] + sum[4]) + (sum[2] + sum[6])) + ((sum[1] + sum[5]) + (sum[3] + sum[7]));
}

cf32 autocorrelate(const cf32* x, size_t n, size_t distance) noexcept {
  cf32 sum[4] = {};
  size_t m = 0;
  for (; m + distance + 4 <= n; m += 4) {
    for (size_t i = 0; i < 4; ++i) {
      sum[i] += matched(x[m + i + distance], x[m + i]);
    }
  }
  cf32 total = (sum[0] + sum[2]) + (sum[1] + sum[3]);
  for (; m + distance < n; ++m) {
    total += matched(x[m + distance], x[m]);
  }
  return total;
}

}  // namespace

const PucchKernels kPucch{"scalar", correlate, match_pilots, combine,      add_matched_data,
                          rotate,   multiply,  energy,       autocorrelate};

}  // namespace gstack::phy::detail::scalar
