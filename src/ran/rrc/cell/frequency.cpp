#include "ran/rrc/cell/frequency.h"

#include <cstdlib>
#include <string>

namespace gstack::ran::rrc {
namespace {

// n78: TS 38.104 V17.23.0 Tables 5.4.2.3-1 (raster of 30 kHz) and 5.4.3.3-1 (SSB of case C)
constexpr uint32_t kFirstArfcn = 620000, kLastArfcn = 653332;
constexpr int64_t kBandStart5khz = 1'860'000, kBandEnd5khz = 1'960'000;  // 500 MHz
constexpr uint16_t kFirstGscn = 7711, kLastGscn = 8051;
constexpr int64_t kStepsPerRb = 24;  // of 15 kHz in an RB of 30 kHz
constexpr int64_t kSsbSteps = 480;   // 240 subcarriers of 30 kHz

// TS 38.104 V17.23.0 Table 5.4.3.1-1: SS_REF = 3000 MHz + N * 1.44 MHz, GSCN = 7499 + N
constexpr uint32_t gscn_to_arfcn(uint32_t gscn) { return 600000 + 96 * (gscn - 7499); }

// Table 13-4 of TS 38.213 V17.14.0: from the first RB of CORESET 0 to the one of the SSB
constexpr int64_t coreset0_offset(uint8_t index) { return 12 + 2 * (index - kFirstCoreset0Index); }

std::string text(int64_t value) { return std::to_string(value); }

// The rest of the plan for one raster point
Result<FrequencyPlan> place(FrequencyPlan plan, std::optional<uint8_t> index) {
  plan.ssb_arfcn = gscn_to_arfcn(plan.gscn);
  const int64_t offset = int64_t{plan.ssb_arfcn} - 240 - plan.point_a_arfcn;
  const int64_t start = kStepsPerRb * plan.offset_to_carrier;
  const int64_t end = start + kStepsPerRb * plan.carrier_n_rb;
  if (offset < start || offset + kSsbSteps > end) {
    return Error{Errc::invalid_argument,
                 "gscn: " + text(plan.gscn) + ": the SSB is not inside the carrier"};
  }
  const int64_t ssb_crb = offset / kStepsPerRb;
  plan.offset_to_point_a = static_cast<uint16_t>(2 * ssb_crb);
  plan.k_ssb = static_cast<uint8_t>(offset - kStepsPerRb * ssb_crb);

  const auto coreset0_start = [&](uint8_t candidate) {
    return ssb_crb - plan.offset_to_carrier - coreset0_offset(candidate);
  };
  const auto fits = [&](uint8_t candidate) {
    const int64_t first = coreset0_start(candidate);
    return first >= 0 && first + kCoreset0Rbs <= plan.carrier_n_rb;
  };
  if (!index) {
    for (uint8_t candidate = kLastCoreset0Index; candidate >= kFirstCoreset0Index; --candidate) {
      if (fits(candidate)) {
        index = candidate;
        break;
      }
    }
    if (!index) {
      return Error{Errc::invalid_argument,
                   "gscn: " + text(plan.gscn) + ": no CORESET 0 of 48 RBs is inside the carrier"};
    }
  } else if (*index < kFirstCoreset0Index || *index > kLastCoreset0Index) {
    return Error{Errc::invalid_argument, "coreset0_index: " + text(*index) + ": not 10, 11 or 12"};
  } else if (!fits(*index)) {
    return Error{Errc::invalid_argument, "coreset0_index: " + text(*index) + " with GSCN " +
                                             text(plan.gscn) +
                                             ": CORESET 0 is not inside the carrier"};
  }
  plan.coreset0_index = *index;
  plan.coreset0_start_rb = static_cast<uint16_t>(coreset0_start(*index));
  return plan;
}

}  // namespace

Result<FrequencyPlan> plan_frequencies(uint32_t carrier_center_arfcn, uint16_t bandwidth_mhz,
                                       std::optional<uint16_t> gscn,
                                       std::optional<uint8_t> coreset0_index) {
  if (bandwidth_mhz != 20 && bandwidth_mhz != 40) {
    return Error{Errc::invalid_argument,
                 "bandwidth_mhz: " + text(bandwidth_mhz) + ": not 20 or 40"};
  }
  // An even value: k_SSB comes out even too, and the SSB is on the 30 kHz grid of the carrier.
  if (carrier_center_arfcn < kFirstArfcn || carrier_center_arfcn > kLastArfcn ||
      carrier_center_arfcn % 2 != 0) {
    return Error{Errc::invalid_argument, "dl_carrier_center_arfcn: " + text(carrier_center_arfcn) +
                                             ": not on the 30 kHz raster of n78, even numbers in " +
                                             text(kFirstArfcn) + "-" + text(kLastArfcn)};
  }
  const int64_t center_5khz = 3 * int64_t{carrier_center_arfcn};
  const int64_t half_channel_5khz = 100 * int64_t{bandwidth_mhz};
  if (center_5khz - half_channel_5khz < kBandStart5khz ||
      center_5khz + half_channel_5khz > kBandEnd5khz) {
    return Error{Errc::invalid_argument, "dl_carrier_center_arfcn: " + text(carrier_center_arfcn) +
                                             ": the channel leaves 3300-3800 MHz"};
  }
  FrequencyPlan plan{};
  plan.carrier_center_arfcn = carrier_center_arfcn;
  plan.carrier_n_rb = bandwidth_mhz == 20 ? 51 : 106;  // TS 38.104 V17.23.0 Table 5.3.2-1
  plan.offset_to_carrier = 0;
  plan.point_a_arfcn = carrier_center_arfcn - 12U * plan.carrier_n_rb;

  if (gscn) {
    if (*gscn < kFirstGscn || *gscn > kLastGscn) {
      return Error{Errc::invalid_argument, "gscn: " + text(*gscn) + ": not in 7711-8051 of n78"};
    }
    plan.gscn = *gscn;
    return place(plan, coreset0_index);
  }
  std::optional<FrequencyPlan> best;
  const auto distance = [&](const FrequencyPlan& candidate) {
    return std::abs(int64_t{candidate.ssb_arfcn} - carrier_center_arfcn);
  };
  for (uint16_t candidate = kFirstGscn; candidate <= kLastGscn; ++candidate) {
    plan.gscn = candidate;
    const Result<FrequencyPlan> placed = place(plan, coreset0_index);
    if (placed && (!best || distance(placed.value()) < distance(*best))) best = placed.value();
  }
  if (!best) {
    return Error{Errc::invalid_argument,
                 "dl_carrier_center_arfcn: " + text(carrier_center_arfcn) +
                     ": no GSCN has an SSB and this CORESET 0 inside the carrier"};
  }
  return *best;
}

}  // namespace gstack::ran::rrc
