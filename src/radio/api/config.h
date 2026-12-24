#pragma once

#include <cstdint>
#include <string>

#include "common/config/config.h"
#include "radio/api/radio.h"

namespace gstack::radio {

// A file of configs/radio.
struct RadioSettings {
  std::string driver;             // for make_radio()
  RadioConfig radio;              // without the carrier: tx_freq_hz and rx_freq_hz
  int64_t delivery_delay_ns = 0;  // for SlotClock (platform.md 4.10)
  std::string rx_path, tx_path;   // for RadioEnv
};

// In: settings.radio.sample_rate_hz, the rate of the cell. It selects the entry of `rates` that
// fills the values which differ per sample rate; a rate without entry is an error.
// The section `loopback` is left to bind(ConfigNode&, HubSettings&).
void bind(ConfigNode& node, RadioSettings& settings);

}  // namespace gstack::radio
