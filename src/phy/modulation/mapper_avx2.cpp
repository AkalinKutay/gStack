#include <immintrin.h>

#include <algorithm>
#include <cstring>

#include "phy/modulation/mapper_kernels.h"

namespace gstack::phy::detail::avx2 {
namespace {

constexpr size_t kBlock = 8;    // symbols, hence Q_m bytes
constexpr size_t kChunk = 256;  // 256QAM symbols, hence bytes, on the stack between two steps

// How the next 8 bytes become four symbols, two axes each: the two bytes that begin with the sign
// go to the upper half of every element, then the sign to bit 31.
struct HalfBlock {
  alignas(32) std::array<uint8_t, 32> bytes;
  alignas(32) std::array<uint32_t, 8> shift;
};
struct Layout {
  std::array<HalfBlock, 2> half;
  // Right shift that leaves the index of the level in the lowest three bits, and which level of
  // the table each of their values stands for.
  alignas(32) std::array<uint32_t, 8> index_shift;
  alignas(32) std::array<uint32_t, 8> level;
};

// first_bit(axis): position of the sign of an axis in the 8 bytes.
template <class FirstBit>
constexpr Layout make_layout(uint32_t index_shift, std::array<uint32_t, 8> level,
                             const FirstBit& first_bit) noexcept {
  Layout layout{};
  for (uint32_t axis = 0; axis < 2 * kBlock; ++axis) {
    HalfBlock& half = layout.half[axis / 8];
    const size_t element = axis % 8;
    const uint32_t bit = first_bit(axis);
    const uint32_t next = bit / 8 + 1;
    half.bytes[4 * element] = 0x80;  // zero
    half.bytes[4 * element + 1] = 0x80;
    half.bytes[4 * element + 2] = static_cast<uint8_t>(next < 8 ? next : 0x80);
    half.bytes[4 * element + 3] = static_cast<uint8_t>(bit / 8);
    half.shift[element] = bit % 8;
    layout.index_shift[element] = index_shift;
  }
  layout.level = level;
  return layout;
}

// Up to 64QAM, straight from the packed bits. Behind the sign come one bit of the other axis and
// then the three bits of the index, which may include bits of the other axis or the next symbol.
using OffsetLayouts = std::array<Layout, 4>;  // by the position of the first bit, 0, 2, 4 or 6
constexpr OffsetLayouts make_layouts(uint32_t qam_order, std::array<uint32_t, 8> level) noexcept {
  OffsetLayouts layouts{};
  for (uint32_t i = 0; i < 4; ++i) {
    layouts[i] = make_layout(27, level, [=](uint32_t axis) noexcept {
      return 2 * i + qam_order * (axis / 2) + axis % 2;
    });
  }
  return layouts;
}
constexpr std::array<OffsetLayouts, 3> kLayouts = {make_layouts(2, {0, 0, 0, 0, 0, 0, 0, 0}),
                                                   make_layouts(4, {0, 0, 0, 0, 1, 1, 1, 1}),
                                                   make_layouts(6, {0, 1, 0, 1, 2, 3, 2, 3})};
// 256QAM behind split_axes().
constexpr Layout kSplitLayout =
    make_layout(28, {0, 1, 2, 3, 4, 5, 6, 7}, [](uint32_t axis) noexcept { return 4 * axis; });

template <class T>
__m256i load(const std::array<T, 32 / sizeof(T)>& values) noexcept {
  return _mm256_load_si256(reinterpret_cast<const __m256i*>(values.data()));
}

// Reads no byte beyond bits + size.
void map_blocks(const Layout& layout, const LevelTable& table, const uint8_t* bits, size_t size,
                size_t block_bytes, cf32* symbols, size_t n) noexcept {
  const __m256 levels = _mm256_permutevar8x32_ps(_mm256_loadu_ps(table.data()), load(layout.level));
  const __m256i index_shift = load(layout.index_shift);
  const __m256i bytes[2] = {load(layout.half[0].bytes), load(layout.half[1].bytes)};
  const __m256i shift[2] = {load(layout.half[0].shift), load(layout.half[1].shift)};
  const auto map_half = [&](__m256i window, size_t half) noexcept {
    const __m256i axes = _mm256_sllv_epi32(_mm256_shuffle_epi8(window, bytes[half]), shift[half]);
    const __m256 level = _mm256_permutevar8x32_ps(levels, _mm256_srlv_epi32(axes, index_shift));
    return _mm256_xor_ps(level, _mm256_and_ps(_mm256_castsi256_ps(axes), _mm256_set1_ps(-0.0F)));
  };

  std::array<uint8_t, 16> last_bytes{};
  while (n != 0) {
    if (size < sizeof(int64_t)) {
      std::memcpy(last_bytes.data(), bits, size);
      bits = last_bytes.data();
      size = last_bytes.size();
    }
    int64_t eight_bytes = 0;
    std::memcpy(&eight_bytes, bits, sizeof(eight_bytes));
    const __m256i window = _mm256_set1_epi64x(eight_bytes);
    const __m256 first = map_half(window, 0);
    const __m256 second = map_half(window, 1);
    if (n < kBlock) {
      alignas(32) std::array<cf32, kBlock> rest;
      _mm256_store_ps(reinterpret_cast<float*>(rest.data()), first);
      _mm256_store_ps(reinterpret_cast<float*>(rest.data() + 4), second);
      std::memcpy(symbols, rest.data(), n * sizeof(cf32));
      return;
    }
    _mm256_storeu_ps(reinterpret_cast<float*>(symbols), first);
    _mm256_storeu_ps(reinterpret_cast<float*>(symbols + 4), second);
    symbols += kBlock;
    n -= kBlock;
    bits += block_bytes;
    size -= block_bytes;
  }
}

// b(0) ... b(7) of every byte to b(0) b(2) b(4) b(6) b(1) b(3) b(5) b(7).
__m256i split_axes(__m256i labels) noexcept {
  // For b(0) ... b(3); the other half of the byte ends up two bits lower.
  const __m256i spread = _mm256_broadcastsi128_si256(_mm_set_epi32(  //
      static_cast<int32_t>(0xCCC88C88), static_cast<int32_t>(0xC4C08480), 0x4C480C08, 0x44400400));
  const __m256i nibble = _mm256_set1_epi8(0x0F);
  const __m256i high = _mm256_and_si256(_mm256_srli_epi16(labels, 4), nibble);
  const __m256i low = _mm256_and_si256(labels, nibble);
  return _mm256_or_si256(_mm256_shuffle_epi8(spread, high),
                         _mm256_srli_epi16(_mm256_shuffle_epi8(spread, low), 2));
}

void map(uint8_t qam_order, const LevelTable& table, const uint8_t* bits, size_t first,
         cf32* symbols, size_t n) noexcept {
  const size_t first_bit = first * qam_order;
  bits += first_bit / 8;
  if (qam_order < 8) {
    const size_t offset = first_bit % 8;  // the 8 Q_m bits of a block still fit in 8 bytes
    map_blocks(kLayouts[qam_order / 2U - 1U][offset / 2], table, bits,
               (offset + n * qam_order + 7) / 8, qam_order, symbols, n);
    return;
  }
  while (n != 0) {
    const size_t chunk = std::min(n, kChunk);
    // Only the part that is written is read. NOLINTNEXTLINE(cppcoreguidelines-pro-type-member-init)
    alignas(32) std::array<uint8_t, kChunk> axes;
    size_t i = 0;
    for (; i + 32 <= chunk; i += 32) {
      const __m256i labels = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(bits + i));
      _mm256_store_si256(reinterpret_cast<__m256i*>(axes.data() + i), split_axes(labels));
    }
    if (i != chunk) {
      std::memcpy(axes.data() + i, bits + i, chunk - i);
      auto* rest = reinterpret_cast<__m256i*>(axes.data() + i);
      _mm256_store_si256(rest, split_axes(_mm256_load_si256(rest)));
    }
    map_blocks(kSplitLayout, table, axes.data(), axes.size(), kBlock, symbols, chunk);
    bits += chunk;
    symbols += chunk;
    n -= chunk;
  }
}

}  // namespace

constexpr MapperKernels kMapper{"avx2", map};

}  // namespace gstack::phy::detail::avx2
