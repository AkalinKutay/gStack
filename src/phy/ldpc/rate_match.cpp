#include "phy/ldpc/rate_match.h"

#include <algorithm>
#include <array>
#include <cstring>

#include "common/simd/cpu.h"
#include "phy/ldpc/encoder_bits.h"
#include "phy/ldpc/rate_match_kernels.h"
#include "phy/ldpc/row_set.h"

namespace gstack::phy {
namespace {

// k_0 = floor(kStart[base graph][rv] * N_cb / (columns * Z_c)) * Z_c, TS 38.212 V17.13.0
// Table 5.4.2.1-2.
constexpr uint32_t kStart[2][4] = {{0, 17, 33, 56}, {0, 13, 25, 43}};

// Calls run(position, count) for every stretch of consecutive positions that a transmission of e
// bits takes from the circular buffer, in the order of transmission. Returns how many positions it
// passes from k0 on, filler bits included.
template <class Run>
uint32_t for_each_run(const LdpcRateMatching& rm, uint32_t e, const Run& run) noexcept {
  uint32_t at = rm.k0;
  uint32_t passed = 0;
  while (e != 0) {
    if (at >= rm.filler_begin && at < rm.filler_end) {
      passed += rm.filler_end - at;
      at = rm.filler_end;
    }
    const uint32_t count = std::min((at < rm.filler_begin ? rm.filler_begin : rm.n_cb) - at, e);
    run(at, count);
    passed += count;
    at += count;
    e -= count;
    if (at == rm.n_cb) {
      at = 0;
    }
  }
  return passed;
}

// n bits of f, first bit most significant, to position `at` of g.
void put_bits(const uint8_t* f, size_t n, uint8_t* g, size_t at) noexcept {
  g += at / 8;
  const size_t right = at % 8;
  const size_t size = (right + n + 7) / 8;  // bytes of g that get a bit
  const uint32_t kept = g[0] & ~(0xFFU >> right);
  if (right == 0) {
    std::memcpy(g, f, size);
  } else {
    size_t i = 0;
    uint32_t before = 0;
    for (; i + 8 <= size; i += 8) {
      uint64_t bits = 0;
      std::memcpy(&bits, f + i, 8);
      bits = __builtin_bswap64(bits);
      const uint64_t out = __builtin_bswap64(bits >> right | uint64_t{before} << (64 - right));
      std::memcpy(g + i, &out, 8);
      before = static_cast<uint32_t>(bits & 0xFF);
    }
    for (; i < size; ++i) {
      g[i] = static_cast<uint8_t>((before << 8 | f[i]) >> right);
      before = f[i];
    }
  }
  g[0] = static_cast<uint8_t>(g[0] | kept);
  if (const size_t rest = (right + n) % 8; rest != 0) {
    g[size - 1] = static_cast<uint8_t>(g[size - 1] & ~(0xFFU >> rest));
  }
}

}  // namespace

namespace detail {
namespace {

struct KernelList {
  std::array<const RateMatchKernels*, 2> table{};
  size_t size = 0;
};

const KernelList& runnable() noexcept {
  static const KernelList list = [] {
    KernelList kernels;
    kernels.table[kernels.size++] = &scalar::kRateMatch;
#if GSTACK_HAVE_AVX2
    if (simd::cpu().avx2) {
      kernels.table[kernels.size++] = &avx2::kRateMatch;
    }
#endif
#if GSTACK_HAVE_NEON
    if (simd::cpu().neon) {
      kernels.table[kernels.size++] = &neon::kRateMatch;
    }
#endif
    return kernels;
  }();
  return list;
}

// Chosen before main(): the first call on a real-time thread must not read the environment.
const RateMatchKernels& kernels() noexcept {
  static const RateMatchKernels& chosen = *runnable().table[runnable().size - 1];
  return chosen;
}
[[maybe_unused]] const RateMatchKernels& at_startup = kernels();

}  // namespace

std::span<const RateMatchKernels* const> runnable_rate_match_kernels() noexcept {
  return std::span(runnable().table).first(runnable().size);
}

void rate_match(const RateMatchKernels& kernels, const LdpcRateMatching& rm, const LdpcCodedBits& d,
                size_t e, uint8_t* g, size_t at) noexcept {
  GSTACK_ASSERT(e <= kMaxRateMatchedBits && e % rm.qm == 0);
  if (e == 0) {
    return;
  }
  // Plain arrays of the largest size: they are not cleared, and only what e needs is touched.
  alignas(kCacheLine)
      uint64_t selected[(kMaxRateMatchedBits + 63) / 64 + kInterleaveReadAheadWords];
  std::fill_n(selected, (e + 63) / 64 + kInterleaveReadAheadWords, uint64_t{0});
  size_t done = 0;
  static_cast<void>(
      for_each_run(rm, static_cast<uint32_t>(e), [&](uint32_t position, uint32_t count) noexcept {
        add_bits(d.words.data(), position, count, selected, done);
        done += count;
      }));
  alignas(kCacheLine) uint8_t f[kMaxRateMatchedBits / 8 + kInterleavePadding];
  kernels.interleave(selected, e / rm.qm, rm.qm, f);
  put_bits(f, e, g, at);
}

void rate_dematch(const RateMatchKernels& kernels, const LdpcRateMatching& rm,
                  std::span<const int8_t> f, bool new_data, int8_t* llr) noexcept {
  GSTACK_ASSERT(f.size() <= kMaxRateMatchedBits && f.size() % rm.qm == 0);
  if (new_data) {
    std::fill_n(llr, rm.n_cb, int8_t{0});
  }
  alignas(kCacheLine) int8_t selected[kMaxRateMatchedBits];
  kernels.deinterleave(f.data(), f.size() / rm.qm, rm.qm, selected);
  const int8_t* next = selected;
  static_cast<void>(for_each_run(rm, static_cast<uint32_t>(f.size()),
                                 [&](uint32_t position, uint32_t count) noexcept {
                                   kernels.add(next, count, llr + position);
                                   next += count;
                                 }));
}

}  // namespace detail

LdpcRateMatching rate_matching(const LdpcSegmentation& segmentation, uint8_t rv,
                               uint8_t qm) noexcept {
  GSTACK_ASSERT(rv < 4 && (qm == 2 || qm == 4 || qm == 6 || qm == 8));
  const uint32_t z = segmentation.lifting_size;
  const BaseGraph& graph = kBaseGraphs[segmentation.base_graph - 1];
  const uint32_t columns = graph.columns - 2U;
  const uint32_t filler_end = (graph.info_columns - 2U) * z;
  return {.base_graph = segmentation.base_graph,
          .qm = qm,
          .lifting_size = segmentation.lifting_size,
          .n_cb = segmentation.n_cb,
          .filler_begin = static_cast<uint16_t>(filler_end - segmentation.filler_bits),
          .filler_end = static_cast<uint16_t>(filler_end),
          .k0 = static_cast<uint16_t>(kStart[segmentation.base_graph - 1][rv] * segmentation.n_cb /
                                      (columns * z) * z)};
}

uint64_t transmitted_rows(const LdpcRateMatching& rm, uint32_t e) noexcept {
  const uint32_t passed = for_each_run(rm, e, [](uint32_t, uint32_t) noexcept {});
  return received_rows(rm.base_graph, rm.lifting_size, rm.n_cb, rm.k0, passed);
}

void rate_match(const LdpcRateMatching& rm, const LdpcCodedBits& d, size_t e, uint8_t* g,
                size_t at) noexcept {
  detail::rate_match(detail::kernels(), rm, d, e, g, at);
}

void rate_dematch(const LdpcRateMatching& rm, std::span<const int8_t> f, bool new_data,
                  int8_t* llr) noexcept {
  detail::rate_dematch(detail::kernels(), rm, f, new_data, llr);
}

}  // namespace gstack::phy
