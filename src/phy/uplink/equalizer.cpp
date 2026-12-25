#include "phy/uplink/equalizer.h"

#include <algorithm>
#include <array>
#include <bit>

#include "common/simd/cpu.h"
#include "phy/uplink/equalizer_kernels.h"

namespace gstack::phy {
namespace detail {
namespace {

struct KernelList {
  std::array<const EqualizerKernels*, 2> table{};
  size_t size = 0;
};

const KernelList& runnable() noexcept {
  static const KernelList list = [] {
    KernelList kernels;
    kernels.table[kernels.size++] = &scalar::kEqualizer;
#if GSTACK_HAVE_AVX2
    if (simd::cpu().avx2) {
      kernels.table[kernels.size++] = &avx2::kEqualizer;
    }
#endif
    return kernels;
  }();
  return list;
}

// Before main(): the first call on a real-time thread must not read the environment.
[[maybe_unused]] const EqualizerKernels& at_startup = equalizer_kernels();

}  // namespace

std::span<const EqualizerKernels* const> runnable_equalizer_kernels() noexcept {
  return std::span(runnable().table).first(runnable().size);
}

const EqualizerKernels& equalizer_kernels() noexcept {
  static const EqualizerKernels& chosen = *runnable().table[runnable().size - 1];
  return chosen;
}

}  // namespace detail

namespace {

// Bit k: subcarrier k of a resource block carries data in OFDM symbol l.
uint32_t data_subcarriers(const ChannelEstimate& estimate, const ChannelEstimate::Hop& hop,
                          size_t l) noexcept {
  constexpr uint32_t kAll = 0xFFF;
  if ((uint32_t{hop.layout.dmrs_symbol_mask} >> l & 1U) == 0) {
    return kAll;
  }
  return !estimate.data_beside_dmrs() ? 0 : estimate.dmrs_offset() == 0 ? 0xAAA : 0x555;
}

}  // namespace

size_t count_data_res(const ChannelEstimate& estimate, size_t l) noexcept {
  const ChannelEstimate::Hop* const hop = estimate.hop_of(l);
  if (hop == nullptr) {
    return 0;
  }
  size_t n_rb = 0;
  for (const RbBlock& block : estimate.blocks()) {
    n_rb += block.n_rb;
  }
  return n_rb * static_cast<size_t>(std::popcount(data_subcarriers(estimate, *hop, l)));
}

size_t equalize(const ResourceGrid& grid, const ChannelEstimate& estimate, size_t l,
                std::span<cf32> symbols, std::span<float> noise_var) noexcept {
  const size_t total = count_data_res(estimate, l);
  GSTACK_ASSERT(symbols.size() >= total && noise_var.size() >= total);
  if (total == 0) {
    return 0;
  }
  const ChannelEstimate::Hop& hop = *estimate.hop_of(l);
  const uint32_t subcarriers = data_subcarriers(estimate, hop, l);
  const ChannelEstimate::SymbolWeights& weights = estimate.weights(l);
  const detail::EqualizerKernels& kernels = detail::equalizer_kernels();

  detail::EqualizerInput in;
  in.n_antennas = estimate.n_antennas();
  in.n_weights = hop.n_dmrs;
  in.weight = weights.weight;
  in.rotation = weights.rotation;
  in.noise_var = estimate.noise_var() + weights.error_var;

  size_t channel_at = 0;
  size_t written = 0;
  for (const RbBlock& block : estimate.blocks()) {
    const size_t first =
        static_cast<size_t>(block.first_rb + hop.layout.rb_shift) * kSubcarriersPerRb;
    const size_t n = block.n_rb * kSubcarriersPerRb;
    const auto point_to = [&](size_t offset) noexcept {
      for (size_t a = 0; a < in.n_antennas; ++a) {
        in.received[a] = grid.symbol(a, l).data() + first + offset;
        for (size_t w = 0; w < in.n_weights; ++w) {
          in.channel[a][w] = estimate.channel(a, hop.first_dmrs + w).data() + channel_at + offset;
        }
      }
    };
    if (std::popcount(subcarriers) == kSubcarriersPerRb) {
      point_to(0);
      kernels.equalize(in, symbols.data() + written, noise_var.data() + written, n);
      written += n;
    } else {
      // All subcarriers first: the gaps between the data are too short for the kernels.
      constexpr size_t kPiece = 8 * kSubcarriersPerRb;
      alignas(kCacheLine) std::array<cf32, kPiece> all_symbols;     // NOLINT(*-member-init)
      alignas(kCacheLine) std::array<float, kPiece> all_noise_var;  // NOLINT(*-member-init)
      for (size_t offset = 0; offset < n; offset += kPiece) {
        const size_t length = std::min(kPiece, n - offset);
        point_to(offset);
        kernels.equalize(in, all_symbols.data(), all_noise_var.data(), length);
        for (size_t k = 0; k < length; ++k) {
          if ((subcarriers >> (k % kSubcarriersPerRb) & 1U) != 0) {
            symbols[written] = all_symbols[k];
            noise_var[written++] = all_noise_var[k];
          }
        }
      }
    }
    channel_at += n;
  }
  return written;
}

}  // namespace gstack::phy
