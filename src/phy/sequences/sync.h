#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

// Synchronization signals, TS 38.211 V17.11.0 7.4.2. n_id is N_ID_cell = 3 N_ID_1 + N_ID_2 < 1008.
namespace gstack::phy {

inline constexpr size_t kSyncLength = 127;
using SyncSequence = std::array<int8_t, kSyncLength>;  // +1 | -1

namespace detail {

// x(i + 7) is the sum of x(i + k) over the set bits k of the taps; bit k of start is x(k).
constexpr std::array<uint8_t, kSyncLength> sync_m_sequence(uint32_t taps, uint32_t start) noexcept {
  std::array<uint8_t, kSyncLength> x{};
  uint32_t state = start;
  for (uint8_t& value : x) {
    value = static_cast<uint8_t>(state & 1);
    uint32_t next = state & taps;
    next ^= next >> 4;
    next ^= next >> 2;
    next ^= next >> 1;
    state = state >> 1 | (next & 1) << 6;
  }
  return x;
}

inline constexpr auto kPssM = sync_m_sequence(0b10001, 0b1110110);
inline constexpr auto kSssM0 = sync_m_sequence(0b10001, 1);
inline constexpr auto kSssM1 = sync_m_sequence(0b00011, 1);

}  // namespace detail

constexpr SyncSequence pss(uint32_t n_id) noexcept {
  const uint32_t shift = 43 * (n_id % 3);
  SyncSequence d{};
  for (size_t n = 0; n < kSyncLength; ++n) {
    d[n] = static_cast<int8_t>(1 - 2 * detail::kPssM[(n + shift) % kSyncLength]);
  }
  return d;
}

constexpr SyncSequence sss(uint32_t n_id) noexcept {
  const uint32_t n_id_1 = n_id / 3;
  const uint32_t m0 = 15 * (n_id_1 / 112) + 5 * (n_id % 3);
  const uint32_t m1 = n_id_1 % 112;
  SyncSequence d{};
  for (size_t n = 0; n < kSyncLength; ++n) {
    d[n] = static_cast<int8_t>((1 - 2 * detail::kSssM0[(n + m0) % kSyncLength]) *
                               (1 - 2 * detail::kSssM1[(n + m1) % kSyncLength]));
  }
  return d;
}

}  // namespace gstack::phy
