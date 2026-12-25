#include "ran/rrc/ue/voice_drx.h"

#include <algorithm>

namespace gstack::ran::rrc {
namespace {

constexpr uint8_t kVoice = 1, kImsSignalling = 5;  // 5QIs

constexpr uint16_t kCycleMs = 40, kOnDurationMs = 10;
constexpr int kSlotsPerMs = 2;
constexpr int kPeriodSlots = 40;  // of CSI and SRS (2.13)
static_assert(kCycleMs * kSlotsPerMs == 2 * kPeriodSlots);

}  // namespace

bool is_voice_call(const Bearers& bearers) {
  const auto is_call = [](const Drb& drb) { return drb.qos.gbr && drb.qos.five_qi == kVoice; };
  return std::any_of(bearers.drbs.begin(), bearers.drbs.end(), is_call) &&
         std::all_of(bearers.drbs.begin(), bearers.drbs.end(),
                     [&](const Drb& drb) { return !drb.qos.gbr || is_call(drb); });
}

uint32_t data_drbs(const Bearers& bearers) {
  uint32_t drbs = 0;
  for (const Drb& drb : bearers.drbs) {
    if (drb.qos.five_qi != kVoice && drb.qos.five_qi != kImsSignalling) {
      drbs |= bit_of(drb.config.id);
    }
  }
  return drbs;
}

DrxConfig voice_drx(const UeL2Config& config) {
  GSTACK_ASSERT(config.csi.period_slots == kPeriodSlots && config.srs.period_slots == kPeriodSlots);
  const int csi = config.csi.offset_slots, srs = config.srs.offset_slots;
  // The one that the other follows within half a period, and the whole ms before it
  const int after_csi = (srs - csi + kPeriodSlots) % kPeriodSlots;
  const int first_ms = (after_csi < kPeriodSlots / 2 ? csi : srs) / kSlotsPerMs;
  // Every cycle has two such places. The UEs share them, so that they do not all listen at once.
  const int place = config.pucch.pucch_index % 2;
  return {.enabled = true,
          .long_cycle_ms = kCycleMs,
          .start_offset_ms = static_cast<uint16_t>(first_ms + place * (kPeriodSlots / kSlotsPerMs)),
          .on_duration_ms = kOnDurationMs,
          .inactivity_ms = 10,
          .rtt_dl_symbols = 56,
          .rtt_ul_symbols = 56,
          .retx_dl_slots = 16,
          .retx_ul_slots = 16};
}

}  // namespace gstack::ran::rrc
