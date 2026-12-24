#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include "common/config/config.h"
#include "common/result.h"
#include "common/time/slot_clock.h"
#include "radio/loopback/channel_hub.h"

namespace gstack::radio {

// Section `loopback` of a file of configs/radio.
struct HubSettings {
  struct Link {
    uint32_t from = 0, to = 0;
    ChannelLink link;
  };
  uint32_t endpoints = 0;  // 0 is the gNB, the others are test UEs
  uint64_t seed = 0;
  std::vector<Link> links;
  std::vector<uint32_t> expect_restart;
};

void bind(ConfigNode& node, HubSettings& settings);

Result<std::shared_ptr<ChannelHub>> make_hub(const HubSettings& settings, uint32_t sample_rate_hz,
                                             SlotClock::Mode mode);

}  // namespace gstack::radio
