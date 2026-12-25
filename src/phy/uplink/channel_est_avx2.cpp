#include <immintrin.h>

#include "common/simd/avx2.h"
#include "phy/uplink/channel_est_kernels.h"

namespace gstack::phy::detail::avx2 {
namespace {

constexpr size_t kVector = 4;  // cf32 of one vector

const float* floats(const cf32* x) noexcept { return reinterpret_cast<const float*>(x); }
float* floats(cf32* x) noexcept { return reinterpret_cast<float*>(x); }
__m256 load(const cf32* x) noexcept { return _mm256_loadu_ps(floats(x)); }
void store(cf32* x, __m256 v) noexcept { _mm256_storeu_ps(floats(x), v); }

// x[0], x[2], x[4], x[6]. Reads up to x[7].
__m256 load_even(const cf32* x) noexcept {
  static_assert(kPilotSpacing == 2);
  const __m256d a = _mm256_castps_pd(load(x));
  const __m256d b = _mm256_castps_pd(load(x + 4));
  return _mm256_castpd_ps(_mm256_permute4x64_pd(_mm256_unpacklo_pd(a, b), 0xD8));
}

void match(const cf32* received, const cf32* reference, cf32* out, size_t n) noexcept {
  size_t m = 0;
  // The vectors reach behind the last pilot, so it is never part of one: it may end the grid.
  for (; m + kVector < n; m += kVector) {
    store(out + m, simd::cmul_conj(load_even(received + kPilotSpacing * m), load(reference + m)));
  }
  for (; m < n; ++m) {
    out[m] = cmul_conj(received[kPilotSpacing * m], reference[m]);
  }
}

// Sums of a[k] b[k] by component, re and im next to each other, and of a[k] times b[k] with re and
// im exchanged.
struct ProductSum {
  __m256 direct = _mm256_setzero_ps(), crossed = _mm256_setzero_ps();

  [[gnu::always_inline]] void add(__m256 a, __m256 b) noexcept {
    direct = _mm256_fmadd_ps(a, b, direct);
    crossed = _mm256_fmadd_ps(a, _mm256_permute_ps(b, 0xB1), crossed);
  }
  // Sum of a[k] conj(b[k]): re re + im im and im re - re im.
  cf32 total() const noexcept {
    const __m256 signs = _mm256_setr_ps(-0.0F, 0.0F, -0.0F, 0.0F, -0.0F, 0.0F, -0.0F, 0.0F);
    return {simd::hsum_f32(direct), simd::hsum_f32(_mm256_xor_ps(crossed, signs))};
  }
};

cf32 dot(const cf32* a, const cf32* b, size_t n) noexcept {
  ProductSum sums[4];
  size_t k = 0;
  for (; k + 4 * kVector <= n; k += 4 * kVector) {
    for (size_t i = 0; i < 4; ++i) {
      sums[i].add(load(a + k + i * kVector), load(b + k + i * kVector));
    }
  }
  for (; k + kVector <= n; k += kVector) {
    sums[0].add(load(a + k), load(b + k));
  }
  cf32 result{};
  for (const ProductSum& sum : sums) {
    result += sum.total();
  }
  for (; k < n; ++k) {
    result += cmul_conj(a[k], b[k]);
  }
  return result;
}

// Two lags at a time: with the exchanged x[m] kept in registers, only the products cost.
void autocorrelate(const cf32* x, size_t n, size_t n_lags, cf32* sum) noexcept {
  size_t d = 0;
  for (; d + 2 <= n_lags; d += 2) {
    __m256 direct[2][2];
    __m256 crossed[2][2];
    for (size_t lag = 0; lag < 2; ++lag) {
      for (size_t i = 0; i < 2; ++i) {
        direct[lag][i] = crossed[lag][i] = _mm256_setzero_ps();
      }
    }
    const size_t common = n - d - 1;  // the products of both lags
    size_t m = 0;
    for (; m + 2 * kVector <= common; m += 2 * kVector) {
      for (size_t i = 0; i < 2; ++i) {
        const __m256 base = load(x + m + i * kVector);
        const __m256 swapped = _mm256_permute_ps(base, 0xB1);
        for (size_t lag = 0; lag < 2; ++lag) {
          const __m256 shifted = load(x + m + d + lag + i * kVector);
          direct[lag][i] = _mm256_fmadd_ps(shifted, base, direct[lag][i]);
          crossed[lag][i] = _mm256_fmadd_ps(shifted, swapped, crossed[lag][i]);
        }
      }
    }
    for (size_t lag = 0; lag < 2; ++lag) {
      ProductSum total;
      total.direct = _mm256_add_ps(direct[lag][0], direct[lag][1]);
      total.crossed = _mm256_add_ps(crossed[lag][0], crossed[lag][1]);
      sum[d + lag] += total.total() + dot(x + m + d + lag, x + m, n - d - lag - m);
    }
  }
  if (d < n_lags) {
    sum[d] += dot(x + d, x, n - d);
  }
}

// first step^k, eight elements per step.
class Phases {
 public:
  explicit Phases(const PhaseSteps& steps) noexcept
      : phase{load(steps.start.data()), load(steps.start.data() + kVector)},
        step_re_(_mm256_set1_ps(steps.step8.real())),
        step_im_(_mm256_set1_ps(steps.step8.imag())) {}
  void advance() noexcept {
    for (__m256& p : phase) {
      p = _mm256_fmaddsub_ps(p, step_re_, _mm256_mul_ps(_mm256_permute_ps(p, 0xB1), step_im_));
    }
  }

  __m256 phase[2];

 private:
  __m256 step_re_, step_im_;
};

void rotate(const cf32* in, cf64 first, cf64 step, cf32* out, size_t n) noexcept {
  Phases phases{PhaseSteps{first, step}};
  size_t k = 0;
  for (; k + 2 * kVector <= n; k += 2 * kVector) {
    for (size_t i = 0; i < 2; ++i) {
      store(out + k + i * kVector, simd::cmul(load(in + k + i * kVector), phases.phase[i]));
    }
    phases.advance();
  }
  alignas(32) cf32 rest[2 * kVector];
  store(rest, phases.phase[0]);
  store(rest + kVector, phases.phase[1]);
  for (size_t i = 0; k + i < n; ++i) {
    out[k + i] = cmul(in[k + i], rest[i]);
  }
}

void taper(const cf32* in, cf64 first, cf64 step, cf32* out, size_t n) noexcept {
  Phases phases{PhaseSteps{first, step}};
  size_t k = 0;
  for (; k + 2 * kVector <= n; k += 2 * kVector) {
    for (size_t i = 0; i < 2; ++i) {
      const __m256 sine = _mm256_movehdup_ps(phases.phase[i]);
      store(out + k + i * kVector,
            _mm256_mul_ps(load(in + k + i * kVector), _mm256_mul_ps(sine, sine)));
    }
    phases.advance();
  }
  alignas(32) cf32 rest[2 * kVector];
  store(rest, phases.phase[0]);
  store(rest + kVector, phases.phase[1]);
  for (size_t i = 0; k + i < n; ++i) {
    out[k + i] = in[k + i] * (rest[i].imag() * rest[i].imag());
  }
}

void apply_rows(const float* rows, size_t length, size_t n_rows, const cf32* in,
                cf32* out) noexcept {
  for (size_t i = 0; i < n_rows; ++i, rows += length) {
    __m256 sum = _mm256_setzero_ps();
    for (size_t j = 0; j < length; j += kRowUnit) {
      // c0 c0 c1 c1 | c2 c2 c3 c3
      const __m256 row =
          _mm256_permutevar_ps(_mm256_broadcast_ps(reinterpret_cast<const __m128*>(rows + j)),
                               _mm256_setr_epi32(0, 0, 1, 1, 2, 2, 3, 3));
      sum = _mm256_fmadd_ps(row, load(in + j), sum);
    }
    _mm_storel_pi(reinterpret_cast<__m64*>(out + i), simd::hsum_cf32(sum));
  }
}

// a0 b0 a1 b1 a2 b2 a3 b3
void store_interleaved(cf32* out, __m256 a, __m256 b) noexcept {
  const __m256d low = _mm256_unpacklo_pd(_mm256_castps_pd(a), _mm256_castps_pd(b));
  const __m256d high = _mm256_unpackhi_pd(_mm256_castps_pd(a), _mm256_castps_pd(b));
  store(out, _mm256_castpd_ps(_mm256_permute2f128_pd(low, high, 0x20)));
  store(out + kVector, _mm256_castpd_ps(_mm256_permute2f128_pd(low, high, 0x31)));
}

template <size_t kVectors>
[[gnu::always_inline]] inline void slide_block(const float* rows, size_t length, const cf32* in,
                                               cf32* out) noexcept {
  __m256 even[kVectors];
  __m256 odd[kVectors];
  for (size_t v = 0; v < kVectors; ++v) {
    even[v] = odd[v] = _mm256_setzero_ps();
  }
  for (size_t j = 0; j < length; ++j) {
    const __m256 a = _mm256_broadcast_ss(rows + j);
    const __m256 b = _mm256_broadcast_ss(rows + length + j);
    for (size_t v = 0; v < kVectors; ++v) {
      const __m256 x = load(in + j + v * kVector);
      even[v] = _mm256_fmadd_ps(x, a, even[v]);
      odd[v] = _mm256_fmadd_ps(x, b, odd[v]);
    }
  }
  for (size_t v = 0; v < kVectors; ++v) {
    store_interleaved(out + 2 * v * kVector, even[v], odd[v]);
  }
}

void slide_two_rows(const float* rows, size_t length, const cf32* in, cf32* out,
                    size_t n) noexcept {
  size_t i = 0;
  // Four vectors keep both multipliers busy during the latency of the sums.
  for (; i + 4 * kVector <= n; i += 4 * kVector) {
    slide_block<4>(rows, length, in + i, out + 2 * i);
  }
  for (; i + kVector <= n; i += kVector) {
    slide_block<1>(rows, length, in + i, out + 2 * i);
  }
  for (; i < n; ++i) {
    apply_rows(rows, length, 2, in + i, out + 2 * i);
  }
}

void project(const cf32* x, const float* table, size_t n, float* sum) noexcept {
  static_assert(kShifts == 16);
  __m256 low = _mm256_setzero_ps();
  __m256 high = _mm256_setzero_ps();
  const float* const parts = floats(x);
  for (size_t r = 0; r < 2 * n; ++r, table += kShifts) {
    const __m256 factor = _mm256_broadcast_ss(parts + r);
    low = _mm256_fmadd_ps(factor, _mm256_loadu_ps(table), low);
    high = _mm256_fmadd_ps(factor, _mm256_loadu_ps(table + 8), high);
  }
  _mm256_storeu_ps(sum, low);
  _mm256_storeu_ps(sum + 8, high);
}

float distance(const cf32* a, const cf32* b, size_t n) noexcept {
  __m256 sum[2] = {_mm256_setzero_ps(), _mm256_setzero_ps()};
  size_t m = 0;
  for (; m + 2 * kVector < n; m += 2 * kVector) {
    for (size_t i = 0; i < 2; ++i) {
      const size_t at = m + i * kVector;
      const __m256 difference = _mm256_sub_ps(load(a + at), load_even(b + kPilotSpacing * at));
      sum[i] = _mm256_fmadd_ps(difference, difference, sum[i]);
    }
  }
  float result = simd::hsum_f32(_mm256_add_ps(sum[0], sum[1]));
  for (; m < n; ++m) {
    const cf32 difference = a[m] - b[kPilotSpacing * m];
    result += difference.real() * difference.real() + difference.imag() * difference.imag();
  }
  return result;
}

}  // namespace

constexpr ChannelEstKernels kChannelEst{"avx2",     match,          autocorrelate, rotate,   taper,
                                        apply_rows, slide_two_rows, project,       distance, dot};

}  // namespace gstack::phy::detail::avx2
