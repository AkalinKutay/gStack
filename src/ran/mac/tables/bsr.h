#pragma once

#include <cstdint>

#include "common/rt/rt_path.h"
#include "common/types.h"
#include "ran/api/types.h"
#include "ran/mac/tables/ts38321.h"

// Buffer sizes of the BSR, TS 38.321 V17.15.0 6.1.3.1: the upper limit of the range in bytes, RLC
// and MAC headers not included. kInf32: more than the largest limit.
namespace gstack::ran {

static_assert(ts38321::kBufferSizes5[31] == kInf32 && ts38321::kBufferSizes8[254] == kInf32);

inline constexpr uint8_t kReservedBufferSize = 255;  // of the 8-bit field

// Short formats; index 0-31.
GSTACK_RT constexpr uint32_t short_bsr_bytes(uint8_t index) noexcept {
  GSTACK_ASSERT(index < 32);
  return ts38321::kBufferSizes5[index];
}

// Long formats; index 0-254.
GSTACK_RT constexpr uint32_t long_bsr_bytes(uint8_t index) noexcept {
  GSTACK_ASSERT(index != kReservedBufferSize);
  return ts38321::kBufferSizes8[index];
}

}  // namespace gstack::ran
