#include "radio/loopback/config.h"

#include <cstdint>
#include <memory>
#include <utility>

namespace gstack::radio {

void bind(ConfigNode& node, HubSettings& settings) {
  node.required("endpoints", settings.endpoints, {1, ChannelHub::kMaxEndpoints});
  node.required("seed", settings.seed);
  const uint32_t last = settings.endpoints == 0 ? 0 : settings.endpoints - 1;
  for (ConfigNode& entry : node.child("links").items()) {
    HubSettings::Link link;
    entry.required("from", link.from, {0, last});
    entry.required("to", link.to, {0, last});
    entry.optional("delay_samples", link.link.delay_samples, {0, kMaxLinkDelay});
    entry.optional("gain_db", link.link.gain_db);
    entry.optional("cfo_hz", link.link.cfo_hz);
    entry.optional("noise_dbfs", link.link.noise_dbfs);
    entry.optional("tdl_profile", link.link.tdl_profile);
    entry.optional("doppler_hz", link.link.doppler_hz);
    entry.optional("erase_probability", link.link.erase_probability, {0, 1});
    entry.optional("erase_samples", link.link.erase_samples);
    settings.links.push_back(link);
  }
  for (ConfigNode& entry : node.child("expect_restart").items()) {
    uint32_t endpoint = 0;
    entry.value(endpoint, {0, last});
    settings.expect_restart.push_back(endpoint);
  }
}

Result<std::shared_ptr<ChannelHub>> make_hub(const HubSettings& settings, uint32_t sample_rate_hz,
                                             SlotClock::Mode mode) {
  Result<std::shared_ptr<ChannelHub>> hub =
      ChannelHub::create(settings.endpoints, sample_rate_hz, settings.seed, mode);
  if (!hub) return hub;
  for (const HubSettings::Link& link : settings.links) {
    hub.value()->set_link(link.from, link.to, link.link);
  }
  for (const uint32_t endpoint : settings.expect_restart) hub.value()->expect_restart(endpoint);
  return hub;
}

}  // namespace gstack::radio
