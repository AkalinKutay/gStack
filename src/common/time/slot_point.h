#pragma once

#include <cstdint>

#include "common/rt/rt_path.h"

namespace gstack {

// Samples since the first DL sample of SFN 0, slot 0 (platform.md 2.5). Never wraps.
using SampleTime = int64_t;

// 30 kHz subcarrier spacing (mu = 1): 20 slots per frame (phy.md 1.1).
struct SlotPoint {
  uint16_t hsfn, sfn;  // 0-1023 each
  uint8_t slot;        // 0-19
  friend constexpr bool operator==(const SlotPoint&, const SlotPoint&) = default;
};

inline constexpr int64_t kSlotsPerFrame = 20, kFrames = 1024, kHyperFrames = 1024;
inline constexpr int64_t kSlotPointPeriod = kSlotsPerFrame * kFrames * kHyperFrames;

// Slot counts are the unwrapped form: slots since SFN 0, slot 0; negative before it.
GSTACK_RT constexpr SlotPoint slot_point(int64_t slot_count) noexcept {
  int64_t index = slot_count % kSlotPointPeriod;
  if (index < 0) index += kSlotPointPeriod;
  const int64_t frame = index / kSlotsPerFrame;
  return {static_cast<uint16_t>(frame / kFrames), static_cast<uint16_t>(frame % kFrames),
          static_cast<uint8_t>(index % kSlotsPerFrame)};
}

GSTACK_RT constexpr uint32_t slot_index(SlotPoint p) noexcept {  // 0 ... kSlotPointPeriod - 1
  return static_cast<uint32_t>((p.hsfn * kFrames + p.sfn) * kSlotsPerFrame + p.slot);
}

GSTACK_RT constexpr SlotPoint operator+(SlotPoint p, int32_t slots) noexcept {
  return slot_point(int64_t{slot_index(p)} + slots);
}

// Signed shortest distance; -kSlotPointPeriod / 2 for two points exactly half a period apart.
GSTACK_RT constexpr int32_t slot_distance(SlotPoint to, SlotPoint from) noexcept {
  int64_t d = int64_t{slot_index(to)} - int64_t{slot_index(from)};
  if (d >= kSlotPointPeriod / 2) d -= kSlotPointPeriod;
  if (d < -kSlotPointPeriod / 2) d += kSlotPointPeriod;
  return static_cast<int32_t>(d);
}

GSTACK_RT constexpr SampleTime slot_start_sample(int64_t slot_count,
                                                 uint32_t slot_samples) noexcept {
  return slot_count * int64_t{slot_samples};
}

// Slot that contains sample t; rounds down, also before SFN 0.
GSTACK_RT constexpr int64_t slot_count_at(SampleTime t, uint32_t slot_samples) noexcept {
  const int64_t n = slot_samples;
  return t / n - (t % n < 0 ? 1 : 0);
}

}  // namespace gstack
