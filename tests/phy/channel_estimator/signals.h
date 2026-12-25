#pragma once

// The transmissions of the tests.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>

#include "phy/uplink/channel_estimator.h"

namespace gstack::phy::test {

constexpr uint16_t symbol_mask(std::initializer_list<unsigned> list) {
  unsigned mask = 0;
  for (const unsigned l : list) {
    mask |= 1U << l;
  }
  return static_cast<uint16_t>(mask);
}

// 14 symbols, mapping type A, l_0 = 2: TS 38.211 V17.11.0 Tables 6.4.1.1.3-3 and 6.4.1.1.3-6.
inline constexpr uint16_t kDmrsPos0 = symbol_mask({2}), kDmrsPos1 = symbol_mask({2, 11}),
                          kDmrsPos2 = symbol_mask({2, 7, 11}),
                          kDmrsPos3 = symbol_mask({2, 5, 8, 11}),
                          kDmrsHopping = symbol_mask({2, 6, 7, 11});

inline UplinkSignal pusch_signal(uint16_t n_rb, uint16_t dmrs_symbol_mask, uint16_t first_rb = 0,
                                 uint8_t port = 0) {
  UplinkSignal signal{};
  signal.dmrs_port = port;
  signal.n_cdm_groups_no_data = 2;
  signal.slot = 8;
  signal.dmrs_scrambling_id = 501;
  signal.grid_start_crb = 7;
  signal.blocks.push_back({first_rb, n_rb});
  signal.hops.push_back({0, 14, dmrs_symbol_mask, 0});
  return signal;
}

// Msg3 and every PUSCH before RRC with hopping.
inline UplinkSignal hopping_pusch_signal(uint16_t n_rb, int16_t shift) {
  UplinkSignal signal = pusch_signal(n_rb, kDmrsHopping);
  signal.hops.clear();
  signal.hops.push_back({0, 7, kDmrsHopping, 0});
  signal.hops.push_back({7, 7, kDmrsHopping, shift});
  return signal;
}

// The smallest grid with room for the signal.
inline size_t grid_rbs(const UplinkSignal& signal) {
  size_t n_rb = 0;
  for (const UplinkHop& hop : signal.hops) {
    for (const RbBlock& block : signal.blocks) {
      n_rb = std::max(n_rb, static_cast<size_t>(block.first_rb + block.n_rb + hop.rb_shift));
    }
  }
  return n_rb;
}

}  // namespace gstack::phy::test
