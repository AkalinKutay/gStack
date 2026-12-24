#pragma once

#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include "common/result.h"
#include "common/rt/guard.h"
#include "common/time/slot_point.h"
#include "common/types.h"
#include "radio/loopback/fading.h"
#include "radio/loopback/fading/tdl.h"

namespace gstack::radio {

inline constexpr uint32_t kRate20 = 23'040'000, kRate40 = 46'080'000;  // cells of 20 and 40 MHz

inline std::unique_ptr<Fading> fading_of(TdlProfile profile, float doppler_hz, uint32_t rate,
                                         uint64_t key) {
  Result<std::unique_ptr<Fading>> made =
      make_fading(static_cast<uint8_t>(profile), doppler_hz, rate, key);
  EXPECT_TRUE(made) << made.error().message;
  return std::move(made).value();
}

inline std::vector<cs16> gains_at(const Fading& fading, SampleTime t) {
  std::vector<cs16> gains(fading.tap_delays().size());
  const rt::RtScope scope;
  fading.gains(t, gains);
  return gains;
}

}  // namespace gstack::radio
