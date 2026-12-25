#pragma once

// Messages of phy/api for the cases of downlink/*.vec, uplink/*.vec and l1/*.vec.

#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include "phy/api/messages.h"
#include "tests/phy/backend/signal.h"
#include "tests/vectors/io/vector_file.h"

namespace gstack::phy::backend {

struct CellShape {
  uint16_t n_rb = 51;
  uint16_t offset_to_carrier = 0;
  uint16_t n_id = 41;
  uint8_t dmrs_type_a_position = 2;
  uint8_t n_rx = 1;
  uint32_t center_arfcn = 640'000;
};

// Where the phase compensation of TS 38.211 V17.11.0 5.4 is neither 1 nor -1, as it is at 3600 MHz:
// there a wrong sign would change nothing.
inline constexpr uint32_t kTurningCenter = 632'628;

// A valid 7D1S2U cell (docs/phy.md 1.3, 1.5): the first SSB of the raster that fits, PRACH format
// A2 in slot 19, no periodic CSI-RS.
ConfigRequest make_cell(const CellShape& shape);
// A cell of l1/downlink.vec: the frequencies and the MIB of the case <name>/cell and the periodic
// CSI-RS that its slots contain.
ConfigRequest cell_of(const vectors::Case& c);

Carrier carrier_of(const ConfigRequest& cell);
// Bit l: symbol l of the slot is a DL or an UL symbol, TS 38.213 V17.14.0 11.1.
uint16_t dl_symbols(const TddPattern& tdd, int64_t slot);
uint16_t ul_symbols(const TddPattern& tdd, int64_t slot);

// downlink/pdcch.vec
PdcchPdu pdcch_of(const vectors::Case& c);
// downlink/pdsch.vec; a redundancy version other than 0 is a retransmission.
PdschPdu pdsch_of(const vectors::Case& c, uint16_t pdu_index);
// downlink/csi_rs.vec
CsiRsPdu csi_rs_of(const vectors::Case& c);
// uplink/pusch*.vec, harq/* of l1/uplink.vec; handle, harq_id and new_data are left to the caller.
PuschPdu pusch_of(const vectors::Case& c);
// uplink/pucch.vec. Formats 0 and 1 do not depend on the resource block, so they get these; the
// cases of format 2 bring their own.
PucchPdu pucch_of(const vectors::Case& c, const ConfigRequest& cell, uint16_t start_prb,
                  uint16_t second_hop_prb);

// The signal of a PUSCH or PUCCH case on the carrier of the cell.
Grid pusch_grid(const vectors::Case& c);
Grid pucch_grid(const vectors::Case& c, const ConfigRequest& cell, const PucchPdu& pdu);

}  // namespace gstack::phy::backend
