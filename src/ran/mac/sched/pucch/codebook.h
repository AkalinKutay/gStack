#pragma once

#include <array>
#include <cstdint>

#include "common/rt/rt_path.h"
#include "ran/mac/harq/harq.h"

namespace gstack::ran {

// Type-2 HARQ-ACK codebook as the UE builds it from the DCIs it has received, TS 38.213 V17.14.0
// 9.1.3.1 and 9.1.3.2: one serving cell, one bit for each PDSCH.
struct AckCodebook {
  uint8_t n_bits;
  std::array<uint8_t, kMaxAcks> bit;  // by DCI, only for received ones
};

inline constexpr uint8_t kNoUlDai = 0xFF;

// n: number of DCIs 1_0 and 1_1 that point to the slot; the counter DAI of number i is i mod 4 (as
// in Dci10.dai). received: bit = number of the DCI. ul_dai: Dci01.dai if the bits go on a PUSCH
// with DCI 0_1, else kNoUlDai.
GSTACK_RT AckCodebook type2_codebook(uint8_t n, uint8_t received, uint8_t ul_dai) noexcept;

}  // namespace gstack::ran
