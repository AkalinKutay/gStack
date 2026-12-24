#pragma once

#include <cstdint>
#include <optional>

#include "common/config/config.h"
#include "common/result.h"
#include "ran/api/config.h"
#include "ran/rrc/codec/broadcast.h"

// The cell from section `cell` of a file in configs/gnb (platform.md 4.7).
namespace gstack::ran::rrc {

// What a file gives; everything else of CellConfig is a decision of ran-protocols.md 6.1 or follows
// from these. The defaults are those of the example cell in 6.1.
struct CellSettings {
  uint32_t dl_carrier_center_arfcn = 0;
  uint16_t bandwidth_mhz = 0;             // 20 | 40
  std::optional<uint16_t> gscn;           // nullopt: found, see plan_frequencies()
  std::optional<uint8_t> coreset0_index;  // nullopt: the largest that fits
  uint16_t phys_cell_id = 0;
  Plmn plmn{};
  uint32_t tac = 0;
  uint64_t nr_cell_identity = 0;  // 36 bits
  StaticVector<Snssai, 8> slices;
  uint16_t max_ue = kMaxUe;
  uint16_t prach_root_sequence_index = 1;  // the first of 22
  // Mean output power of the whole carrier at the antenna port; SIB1 tells the UE the power of one
  // subcarrier, and the UE takes the path loss from it.
  float tx_power_dbm = 0;
  float dl_rms_dbfs = -14;  // of the samples for the radio, phy.md 2.5
  // Received powers for a noise figure of 10 dB
  int16_t preamble_target_power_dbm = -104;
  int16_t p0_nominal_pusch_dbm = -96, p0_nominal_pucch_dbm = -100;
  int16_t q_rx_lev_min_dbm = -130;
  uint16_t default_paging_cycle_frames = 128;
  bool ims_emergency_support = false;
};

// Errc::invalid_argument: the cell cannot be on the air; the text is "<key of the section>: <why>".
// In what it returns everything is filled in, ConfigRequest.ssb.mib included, and SIB1 can be
// encoded.
Result<CellConfig> make_cell(const CellSettings& settings);

// Reads the section. nr_cell_identity is gnb_id, whose length is gnb_id_bits, followed by the key
// cell_id. A rule that make_cell() finds broken is a problem of its key, so finish() on the root
// fails and the process does not start.
void bind(ConfigNode& node, uint32_t gnb_id, uint8_t gnb_id_bits, CellConfig& cell, SiConfig& si);

}  // namespace gstack::ran::rrc
