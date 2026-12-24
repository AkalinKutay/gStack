#pragma once

// Kernels behind rate_match() and rate_dematch(). Internal to ldpc/ and its tests.

#include <cstddef>
#include <cstdint>
#include <span>

#include "phy/ldpc/rate_match.h"

namespace gstack::phy::detail {

// How far interleave() may reach behind its arrays.
inline constexpr size_t kInterleaveReadAheadWords = 5;
inline constexpr size_t kInterleavePadding = 256;

struct RateMatchKernels {
  const char* name;
  // Bit interleaving of 5.4.2.2: f_(i + j Q_m) = e_(i columns + j). e: Q_m * columns bits, bit i is
  // bit 63 - i % 64 of word i / 64; f: first bit most significant. Reads up to
  // kInterleaveReadAheadWords behind e and writes up to kInterleavePadding bytes behind f; whatever
  // stands behind the last bit of f has no meaning.
  void (*interleave)(const uint64_t* e, size_t columns, size_t qm, uint8_t* f) noexcept;
  // The inverse for LLRs: e_(i columns + j) = f_(i + j Q_m).
  void (*deinterleave)(const int8_t* f, size_t columns, size_t qm, int8_t* e) noexcept;
  // sum[i] += e[i], saturating.
  void (*add)(const int8_t* e, size_t n, int8_t* sum) noexcept;
};

namespace scalar {
extern const RateMatchKernels kRateMatch;
}  // namespace scalar
namespace avx2 {
extern const RateMatchKernels kRateMatch;
}  // namespace avx2
namespace neon {
extern const RateMatchKernels kRateMatch;
}  // namespace neon

// Every path that this build contains and this process may use, scalar first. For tests and
// benchmarks; rate_match() and rate_dematch() use the last one.
std::span<const RateMatchKernels* const> runnable_rate_match_kernels() noexcept;

// rate_match() and rate_dematch() on a given path.
void rate_match(const RateMatchKernels& kernels, const LdpcRateMatching& rm, const LdpcCodedBits& d,
                size_t e, uint8_t* g, size_t at) noexcept;
void rate_dematch(const RateMatchKernels& kernels, const LdpcRateMatching& rm,
                  std::span<const int8_t> f, bool new_data, int8_t* llr) noexcept;

}  // namespace gstack::phy::detail
