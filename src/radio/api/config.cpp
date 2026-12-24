#include "radio/api/config.h"

#include <cstdint>
#include <string>

namespace gstack::radio {
namespace {

constexpr uint32_t kSlotsPerSecond = 2000;  // 30 kHz subcarrier spacing, as SlotClock

// Lower limit until gstack-radio-probe has measured it: 19.2 us on USB, 3 us until radio-rx runs
// and 5 us of conversion (platform.md 4.10). Drivers without a device deliver at once.
constexpr int64_t kUhdDeliveryDelayNs = 27'000;

struct RateSettings {
  uint32_t sample_rate_hz = 0, samples_per_packet = 0, tx_lead_samples = 0, tx_tail_samples = 0;
  int32_t tx_rx_offset_samples = 0;
  int64_t delivery_delay_ns = 0;
  std::string wire_format = "sc16";
};

void bind(ConfigNode& node, RateSettings& rate) {
  node.required("sample_rate_hz", rate.sample_rate_hz, {kSlotsPerSecond, 1'000'000'000});
  node.required("samples_per_packet", rate.samples_per_packet, {1, 1'000'000});
  node.optional("tx_lead_samples", rate.tx_lead_samples);
  node.optional("tx_tail_samples", rate.tx_tail_samples);
  node.optional("tx_rx_offset_samples", rate.tx_rx_offset_samples);
  node.optional("delivery_delay_ns", rate.delivery_delay_ns, {0, 1'000'000});
  node.choice<std::string>("wire_format", rate.wire_format, {{"sc16", "sc16"}, {"sc12", "sc12"}});
  if (rate.sample_rate_hz % kSlotsPerSecond != 0) {
    node.fail("sample_rate_hz: a slot of 500 us is not a whole number of samples");
  } else if (rate.samples_per_packet != 0 &&
             rate.sample_rate_hz / kSlotsPerSecond % rate.samples_per_packet != 0) {
    node.fail("samples_per_packet does not divide the slot of " +
              std::to_string(rate.sample_rate_hz / kSlotsPerSecond) + " samples");
  }
}

}  // namespace

void bind(ConfigNode& node, RadioSettings& settings) {
  RadioConfig& radio = settings.radio;
  node.required("driver", settings.driver);
  node.choice<std::string>("driver", settings.driver,
                           {{"uhd", "uhd"}, {"file", "file"}, {"loopback", "loopback"}});

  node.optional("master_clock_hz", radio.master_clock_hz, {0, 1e9});
  node.optional("tx_gain_db", radio.tx_gain_db);
  node.optional("rx_gain_db", radio.rx_gain_db);
  node.optional("tx_bandwidth_hz", radio.tx_bandwidth_hz, {0, 1e9});
  node.optional("rx_bandwidth_hz", radio.rx_bandwidth_hz, {0, 1e9});
  node.optional("rx_antenna", radio.rx_antenna);
  node.optional("clock_source", radio.clock_source);
  node.optional("time_source", radio.time_source);
  node.optional("tx_min_lead_us", radio.tx_min_lead_us, {0, 100'000});
  node.optional("device_args", radio.device_args);

  ConfigNode rates = node.child("rates");
  bool found = false;
  for (ConfigNode& entry : rates.items()) {
    RateSettings rate;
    if (settings.driver == "uhd") rate.delivery_delay_ns = kUhdDeliveryDelayNs;
    bind(entry, rate);
    if (rate.sample_rate_hz != radio.sample_rate_hz) continue;
    if (found) entry.fail("second entry for this sample rate");
    found = true;
    radio.slot_samples = rate.sample_rate_hz / kSlotsPerSecond;
    radio.samples_per_packet = rate.samples_per_packet;
    radio.tx_lead_samples = rate.tx_lead_samples;
    radio.tx_tail_samples = rate.tx_tail_samples;
    radio.tx_rx_offset_samples = rate.tx_rx_offset_samples;
    radio.wire_format = rate.wire_format;
    settings.delivery_delay_ns = rate.delivery_delay_ns;
  }
  if (!found) {
    rates.fail("no entry for the sample rate of the cell, " +
               std::to_string(static_cast<int64_t>(radio.sample_rate_hz)) + " Hz");
  }

  if (settings.driver == "file") {
    ConfigNode file = node.child("file");
    file.optional("rx", settings.rx_path);
    file.optional("tx", settings.tx_path);
    if (settings.rx_path.empty() && settings.tx_path.empty()) file.fail("needs rx, tx or both");
  }
}

}  // namespace gstack::radio
