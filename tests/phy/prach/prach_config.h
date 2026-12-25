#pragma once

#include <cstdint>

#include "phy/api/messages.h"

namespace gstack::phy {

struct CellOptions {
  uint8_t format = kPrachFormatA2;
  uint16_t n_rb = 51;
  uint8_t n_rx = 2;
  uint8_t zcz_config = 14;  // N_CS = 46
  uint16_t root_sequence_index = 0;
  uint16_t offset_to_carrier = 0;
  uint16_t freq_start_crb = 4;
  uint8_t n_fdm = 1;
  uint16_t fft_size = 0;  // 0: the smallest one that phy.md 1.2 uses for the bandwidth
};

inline ConfigRequest make_config(const CellOptions& options) {
  ConfigRequest config{};
  config.offset_to_carrier = options.offset_to_carrier;
  config.carrier_n_rb = options.n_rb;
  config.scs_mu = 1;
  config.fft_size = options.fft_size != 0 ? options.fft_size
                                          : static_cast<uint16_t>(options.n_rb == 51 ? 768 : 1'536);
  config.sample_rate_hz = 30'000U * config.fft_size;
  config.n_tx = 1;
  config.n_rx = options.n_rx;
  config.prach = {
      .config_index = static_cast<uint8_t>(options.format == kPrachFormatA2 ? 100 : 159),
      .format = options.format,
      .zcz_config = options.zcz_config,
      .n_fdm = options.n_fdm,
      .restricted_set = kUnrestrictedSet,
      .scs_mu = 1,
      .root_sequence_index = options.root_sequence_index,
      .freq_start_crb = options.freq_start_crb};
  return config;
}

// The occasion of prach-ConfigurationIndex 100 (A2) or 159 (B4), phy.md 3.2.
inline PrachPdu make_pdu(uint8_t format, uint8_t fd_occasion = 0) {
  return {.format = format,
          .start_symbol = static_cast<uint8_t>(format == kPrachFormatA2 ? 9 : 0),
          .n_occasions_time = 1,
          .fd_occasion = fd_occasion};
}

}  // namespace gstack::phy
