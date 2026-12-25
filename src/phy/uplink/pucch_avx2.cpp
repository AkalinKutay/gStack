#include <immintrin.h>

#include "common/simd/avx2.h"
#include "phy/uplink/pucch_kernels.h"

namespace gstack::phy::detail::avx2 {
namespace {

__m256 load(const cf32* from) noexcept {
  return _mm256_loadu_ps(reinterpret_cast<const float*>(from));
}

void store(cf32* to, __m256 value) noexcept {
  _mm256_storeu_ps(reinterpret_cast<float*>(to), value);
}

__m128 load_pair(const cf32* from) noexcept {
  return _mm_loadu_ps(reinterpret_cast<const float*>(from));
}

// in[0], in[1], in[2], in[3] taken from two pairs.
__m256 load_pairs(const cf32* low, const cf32* high) noexcept {
  return _mm256_insertf128_ps(_mm256_castps128_ps256(load_pair(low)), load_pair(high), 1);
}

void correlate(const cf32* received, const cf32* sequence, cf32* out) noexcept {
  alignas(32) cf32 matched[12];
  for (size_t k = 0; k < 12; k += 4) {
    _mm256_store_ps(reinterpret_cast<float*>(matched + k),
                    simd::cmul_conj(load(received + k), load(sequence + k)));
  }
  __m256 sum0 = _mm256_setzero_ps();
  __m256 sum1 = _mm256_setzero_ps();
  __m256 sum2 = _mm256_setzero_ps();
  for (size_t k = 0; k < 12; ++k) {
    const auto* const x = reinterpret_cast<const float*>(matched + k);
    const __m256 re = _mm256_broadcast_ss(x);
    const __m256 im = _mm256_broadcast_ss(x + 1);
    const cf32* const value = kShiftPhases.value[k];
    const cf32* const times_j = kShiftPhases.times_j[k];
    sum0 = _mm256_fmadd_ps(im, load(times_j), _mm256_fmadd_ps(re, load(value), sum0));
    sum1 = _mm256_fmadd_ps(im, load(times_j + 4), _mm256_fmadd_ps(re, load(value + 4), sum1));
    sum2 = _mm256_fmadd_ps(im, load(times_j + 8), _mm256_fmadd_ps(re, load(value + 8), sum2));
  }
  store(out, sum0);
  store(out + 4, sum1);
  store(out + 8, sum2);
}

void match_pilots(const cf32* received, const cf32* reference, cf32* out, size_t n_rb) noexcept {
  for (size_t rb = 0; rb < n_rb; ++rb) {
    // Subcarriers 1, 4 and 7, 10: the first of (1, 2) and the last of (3, 4), and so on.
    const cf32* const y = received + 12 * rb;
    const __m256 first = load_pairs(y + 1, y + 7);
    const __m256 second = load_pairs(y + 3, y + 9);
    const __m256 pilots = _mm256_castpd_ps(
        _mm256_shuffle_pd(_mm256_castps_pd(first), _mm256_castps_pd(second), 0b1010));
    store(out + 4 * rb, simd::cmul_conj(pilots, load(reference + 4 * rb)));
  }
}

// Four outputs at a time, kVectors times.
template <size_t kVectors>
void combine_columns(const float* matrix, const cf32* in, size_t n_in, cf32* out,
                     size_t n_out) noexcept {
  __m256 sums[kVectors];
  for (__m256& sum : sums) {
    sum = _mm256_setzero_ps();
  }
  for (size_t i = 0; i < n_in; ++i, matrix += n_out) {
    const __m256 value =
        _mm256_castpd_ps(_mm256_broadcast_sd(reinterpret_cast<const double*>(in + i)));
    for (size_t v = 0; v < kVectors; ++v) {
      const __m128 weights = _mm_loadu_ps(matrix + 4 * v);
      const __m256 twice = _mm256_permutevar8x32_ps(_mm256_castps128_ps256(weights),
                                                    _mm256_setr_epi32(0, 0, 1, 1, 2, 2, 3, 3));
      sums[v] = _mm256_fmadd_ps(twice, value, sums[v]);
    }
  }
  for (size_t v = 0; v < kVectors; ++v) {
    store(out + 4 * v, sums[v]);
  }
}

void combine(const float* matrix, const cf32* in, size_t n_in, cf32* out, size_t n_out) noexcept {
  size_t j = 0;
  for (; j + 32 <= n_out; j += 32) {
    combine_columns<8>(matrix + j, in, n_in, out + j, n_out);
  }
  for (; j + 16 <= n_out; j += 16) {
    combine_columns<4>(matrix + j, in, n_in, out + j, n_out);
  }
  for (; j < n_out; j += 4) {
    combine_columns<1>(matrix + j, in, n_in, out + j, n_out);
  }
}

void add_matched_data(const cf32* received, const cf32* channel, cf32* sum, size_t n_rb) noexcept {
  for (size_t rb = 0; rb < n_rb; ++rb) {
    const cf32* const y = received + 12 * rb;
    const cf32* const h = channel + 8 * rb;
    cf32* const to = sum + 8 * rb;
    // Subcarriers 0, 2, 3, 5 and 6, 8, 9, 11: the ends of (0, 1), (2, 3), (4, 5).
    const auto data_of = [](const cf32* half) noexcept {
      const __m256 outer = load_pairs(half, half + 4);
      const __m256 inner = _mm256_castps128_ps256(load_pair(half + 2));
      // outer: 0 1 | 4 5, inner: 2 3 | -
      const __m256i order = _mm256_setr_epi32(0, 1, 0, 1, 2, 3, 6, 7);
      const __m256 ends = _mm256_permutevar8x32_ps(outer, order);    // 0 0 | 1 5
      const __m256 middle = _mm256_permutevar8x32_ps(inner, order);  // 2 2 | 3 -
      return _mm256_blend_ps(ends, middle, 0b00111100);
    };
    store(to, _mm256_add_ps(load(to), simd::cmul_conj(data_of(y), load(h))));
    store(to + 4, _mm256_add_ps(load(to + 4), simd::cmul_conj(data_of(y + 6), load(h + 4))));
  }
}

void rotate(const cf32* in, cf32 first, cf32 step, cf32* out, size_t n) noexcept {
  const auto in_all_places = [](cf32 value) noexcept {
    return _mm256_castpd_ps(_mm256_broadcast_sd(reinterpret_cast<const double*>(&value)));
  };
  const auto product = [&](cf32 a, cf32 b) noexcept {
    alignas(32) cf32 result[4];
    _mm256_store_ps(reinterpret_cast<float*>(result),
                    simd::cmul(in_all_places(a), in_all_places(b)));
    return result[0];
  };
  const cf32 step2 = product(step, step);
  alignas(32) const cf32 phases[4] = {first, product(first, step), product(first, step2),
                                      product(first, product(step2, step))};
  __m256 phase = load(phases);
  const __m256 next = in_all_places(product(step2, step2));
  for (size_t k = 0; k < n; k += 4) {
    store(out + k, simd::cmul(load(in + k), phase));
    phase = simd::cmul(phase, next);
  }
}

void multiply(const cf32* a, const cf32* b, cf32* out, size_t n) noexcept {
  for (size_t k = 0; k < n; k += 4) {
    store(out + k, simd::cmul(load(a + k), load(b + k)));
  }
}

float energy(const cf32* x, size_t n) noexcept {
  __m256 sum = _mm256_setzero_ps();
  for (size_t m = 0; m < n; m += 4) {
    const __m256 value = load(x + m);
    sum = _mm256_fmadd_ps(value, value, sum);
  }
  return simd::hsum_f32(sum);
}

cf32 autocorrelate(const cf32* x, size_t n, size_t distance) noexcept {
  const auto load_one = [](const cf32* from) noexcept {
    return _mm256_castpd_ps(
        _mm256_castpd128_pd256(_mm_load_sd(reinterpret_cast<const double*>(from))));
  };
  __m256 sum = _mm256_setzero_ps();
  size_t m = 0;
  for (; m + distance + 4 <= n; m += 4) {
    sum = _mm256_add_ps(sum, simd::cmul_conj(load(x + m + distance), load(x + m)));
  }
  __m128 total = simd::hsum_cf32(sum);
  for (; m + distance < n; ++m) {
    const __m256 product = simd::cmul_conj(load_one(x + m + distance), load_one(x + m));
    total = _mm_add_ps(total, _mm256_castps256_ps128(product));
  }
  alignas(16) cf32 result[2];
  _mm_store_ps(reinterpret_cast<float*>(result), total);
  return result[0];
}

}  // namespace

const PucchKernels kPucch{"avx2", correlate, match_pilots, combine,      add_matched_data,
                          rotate, multiply,  energy,       autocorrelate};

}  // namespace gstack::phy::detail::avx2
