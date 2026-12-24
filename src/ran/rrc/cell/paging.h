#pragma once

#include <algorithm>
#include <cstdint>

#include "ran/api/config.h"
#include "ran/api/ngap.h"

namespace gstack::ran::rrc {

// When a UE wakes up: sfn mod cycle_frames == offset, TS 38.304 V17.11.0 7.1 with the
// nAndPagingFrameOffset halfT 0 and the ns one of SIB1. `sfn` in Page and SlotPoint is mod 1024, a
// multiple of every cycle.
struct PagingFrames {
  uint16_t cycle_frames, offset;
};

// ue_cycle_frames: the DRX cycle the UE has asked the AMF for; 0: none (PagingRequest).
constexpr PagingFrames paging_frames(const CellConfig& cell, const FiveGSTmsi& ue,
                                     uint16_t ue_cycle_frames) noexcept {
  const uint16_t cycle = ue_cycle_frames == 0
                             ? cell.default_paging_cycle_frames
                             : std::min(cell.default_paging_cycle_frames, ue_cycle_frames);
  const uint32_t ue_id = ue.tmsi % 1024;  // the low bits of the 5G-S-TMSI
  const uint32_t n_paging_frames = cycle / 2U;
  return {cycle, static_cast<uint16_t>(2 * (ue_id % n_paging_frames))};
}

}  // namespace gstack::ran::rrc
