#include <array>
#include <cstddef>
#include <cstdint>

#include "common/simd/avx2.h"
#include "radio/loopback/kernels.h"

namespace gstack::radio {
namespace {

constexpr size_t kStep = 8;  // complex samples per vector

__m256i load(const void* p) noexcept { return _mm256_loadu_si256(static_cast<const __m256i*>(p)); }
void store(void* p, __m256i v) noexcept { _mm256_storeu_si256(static_cast<__m256i*>(p), v); }

// Rounding shift by the same count in all lanes.
class Rounding {
 public:
  explicit Rounding(int shift) noexcept
      : half_(_mm256_set1_epi32(shift == 0 ? 0 : 1 << (shift - 1))),
        shift_(_mm_cvtsi32_si128(shift)) {}
  __m256i operator()(__m256i v) const noexcept {
    return _mm256_sra_epi32(_mm256_add_epi32(v, half_), shift_);
  }

 private:
  __m256i half_;
  __m128i shift_;
};

// Pairs of 16-bit numbers (low, high) from the low halves of 32-bit lanes.
__m256i pair(__m256i low, __m256i high) noexcept {
  return _mm256_blend_epi16(low, _mm256_slli_epi32(high, 16), 0xAA);
}

// With a factor as the pairs (re, -im) and (im, re), madd gives both parts of a product.
struct FactorPairs {
  __m256i for_i, for_q;
};
FactorPairs pairs_of(__m256i re, __m256i im) noexcept {
  return {pair(re, _mm256_sub_epi32(_mm256_setzero_si256(), im)), pair(im, re)};
}

void add(std::array<int32_t, kBlockSamples>& sum, size_t k, __m256i v) noexcept {
  store(&sum[k], _mm256_add_epi32(load(&sum[k]), v));
}

void add_scaled(const Block& x, const Factor& f, BlockSum& sum) noexcept {
  const Rounding round(f.shift);
  const FactorPairs factor = pairs_of(_mm256_set1_epi32(f.re), _mm256_set1_epi32(f.im));
  for (size_t k = 0; k < kBlockSamples; k += kStep) {
    const __m256i samples = load(&x[k]);
    add(sum.i, k, round(_mm256_madd_epi16(samples, factor.for_i)));
    add(sum.q, k, round(_mm256_madd_epi16(samples, factor.for_q)));
  }
}

void add_turning(const Block& x, const Factor& f, const Block& turn, BlockSum& sum) noexcept {
  const Rounding round(f.shift), round_turn(kTurnBits);
  const FactorPairs start = pairs_of(_mm256_set1_epi32(f.re), _mm256_set1_epi32(f.im));
  for (size_t k = 0; k < kBlockSamples; k += kStep) {
    const __m256i turns = load(&turn[k]);
    const FactorPairs factor = pairs_of(round_turn(_mm256_madd_epi16(turns, start.for_i)),
                                        round_turn(_mm256_madd_epi16(turns, start.for_q)));
    const __m256i samples = load(&x[k]);
    add(sum.i, k, round(_mm256_madd_epi16(samples, factor.for_i)));
    add(sum.q, k, round(_mm256_madd_epi16(samples, factor.for_q)));
  }
}

template <int kBits>
__m256i rotl(__m256i v) noexcept {
  return _mm256_or_si256(_mm256_slli_epi32(v, kBits), _mm256_srli_epi32(v, 32 - kBits));
}

void add_noise(const RandomState& random, const NoiseTables& tables, int shift,
               BlockSum& sum) noexcept {
  const Rounding round(shift);
  const __m256i radius_mask = _mm256_set1_epi32((1 << kRadiusBits) - 1);
  const __m256i one = _mm256_set1_epi32(1), bias = _mm256_set1_epi32(127 * 256);
  __m256i s0 = load(&random[0]), s1 = load(&random[1]);
  __m256i s2 = load(&random[2]), s3 = load(&random[3]);

  // Block by block in three passes: a vector load right after the single stores it covers would
  // have to wait for them.
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-member-init): every element is written below
  alignas(32) std::array<uint32_t, kBlockSamples> angle_step, radius_step;
  for (size_t k = 0; k < kBlockSamples; k += kStep) {
    const __m256i words = _mm256_add_epi32(rotl<7>(_mm256_add_epi32(s0, s3)), s0);
    const __m256i shifted = _mm256_slli_epi32(s1, 9);
    s2 = _mm256_xor_si256(s2, s0);
    s3 = _mm256_xor_si256(s3, s1);
    s1 = _mm256_xor_si256(s1, s2);
    s0 = _mm256_xor_si256(s0, s3);
    s2 = _mm256_xor_si256(s2, shifted);
    s3 = rotl<11>(s3);

    const __m256i bits = _mm256_and_si256(words, radius_mask);
    const __m256i uniform = _mm256_or_si256(_mm256_add_epi32(bits, bits), one);
    const __m256i exponent =
        _mm256_srli_epi32(_mm256_castps_si256(_mm256_cvtepi32_ps(uniform)), 15);
    store(&angle_step[k], _mm256_srli_epi32(words, kRadiusBits));
    store(&radius_step[k], _mm256_sub_epi32(exponent, bias));
  }
  // Single loads: efficiency cores need more time for a gather.
  alignas(32) Block angle;
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-member-init): every element is written below
  alignas(32) std::array<int32_t, kBlockSamples> radius;
  for (size_t k = 0; k < kBlockSamples; ++k) {
    angle[k] = tables.angle[angle_step[k]];
    radius[k] = tables.radius[radius_step[k]];
  }
  for (size_t k = 0; k < kBlockSamples; k += kStep) {
    const __m256i angles = load(&angle[k]), radii = load(&radius[k]);
    add(sum.i, k, round(_mm256_madd_epi16(angles, radii)));
    add(sum.q, k, round(_mm256_madd_epi16(angles, _mm256_slli_epi32(radii, 16))));
  }
}

void round(const BlockSum& sum, cs16* out) noexcept {
  const Rounding whole(8);
  const __m256i interleave = _mm256_setr_epi8(               //
      0, 1, 8, 9, 2, 3, 10, 11, 4, 5, 12, 13, 6, 7, 14, 15,  //
      0, 1, 8, 9, 2, 3, 10, 11, 4, 5, 12, 13, 6, 7, 14, 15);
  for (size_t k = 0; k < kBlockSamples; k += kStep) {
    const __m256i packed = _mm256_packs_epi32(whole(load(&sum.i[k])), whole(load(&sum.q[k])));
    store(out + k, _mm256_shuffle_epi8(packed, interleave));
  }
}

}  // namespace

const ChannelKernels channel_kernels_avx2 = {add_scaled, add_turning, add_noise, round};

}  // namespace gstack::radio
