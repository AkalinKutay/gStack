#pragma once

// PUSCH requirements of TS 38.104 V17.23.0 8.2.1: fixed reference channels of 20 and 40 MHz at 30
// kHz with 2 receive antennas (phy.md 8.4). Mapping type A, 14 symbols, DM-RS of type 1 with pos1,
// two CDM groups without data.

#include <array>
#include <cstdint>
#include <span>

#include "tests/phy/channel_estimator/uplink_channel.h"
#include "tests/phy/pusch/pusch_pdus.h"

namespace gstack::phy::test {

struct ReferenceChannel {
  const char* name;
  uint16_t n_rb;
  uint8_t qam_order;
  uint16_t code_rate_x10240;
  uint32_t tb_bits;  // Annex A
  std::span<const Path> paths;
  double doppler_hz;
  double snr_db;  // for 70 % of the maximum throughput
};

inline constexpr std::array<ReferenceChannel, 7> kReferenceChannels = {{
    {"G_FR1_A3_12", 51, 2, 1930, 2792, kTdlB100, 400, -2.9},
    {"G_FR1_A4_12", 51, 4, 6580, 18960, kTdlC300, 100, 10.2},
    {"G_FR1_A5_12", 51, 6, 5670, 24576, kTdlA30, 10, 12.5},
    {"G_FR1_A3_13", 106, 2, 1930, 5768, kTdlB100, 400, -2.5},
    {"G_FR1_A4_13", 106, 4, 6580, 38936, kTdlC300, 100, 10.0},
    {"G_FR1_A5_13", 106, 6, 5670, 50184, kTdlA30, 10, 12.4},
    {"G_FR1_A9_4", 106, 8, 6825, 81976, kTdlA30, 10, 19.9},
}};

inline PuschPdu pdu_of(const ReferenceChannel& c) {
  return make_pdu({.n_rb = c.n_rb,
                   .qam_order = c.qam_order,
                   .code_rate_x10240 = c.code_rate_x10240,
                   .carrier_n_rb = c.n_rb});
}
inline const PuschCell& cell_of(const ReferenceChannel& c) {
  return c.n_rb == 51 ? kCell : kCell40;
}

}  // namespace gstack::phy::test
