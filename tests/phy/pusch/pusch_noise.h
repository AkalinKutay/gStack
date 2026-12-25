#pragma once

#include <cmath>
#include <random>
#include <vector>

#include "phy/common/resource_grid.h"
#include "tests/phy/channel_estimator/uplink_channel.h"

namespace gstack::phy::test {

// One antenna behind a channel of constant power with a random phase.
inline ResourceGrid with_noise(const ResourceGrid& sent, double snr_db, std::mt19937_64& random) {
  std::vector<Response> response;
  response.emplace_back(ChannelSpec{}, sent.n_subcarriers(), random);
  ResourceGrid received(1, sent.n_rb());
  receive(sent, response, std::pow(10, -snr_db / 10), random, received);
  return received;
}

}  // namespace gstack::phy::test
