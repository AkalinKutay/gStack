#pragma once

#include "common/metrics/metrics.h"
#include "ran/pdcp/pdcp.h"

namespace gstack::ran::pdcp {

// What PDCP drops, and why. The names of the test UE start with "ue_".
struct Counters {
  explicit Counters(PdcpSide side);

  // pdcp_rx_dropped{...}
  metrics::Counter& stale;      // of another epoch (9.5)
  metrics::Counter& malformed;  // too short, reserved PDU type, a Control PDU nobody asked for
  metrics::Counter& integrity;  // wrong MAC-I
  metrics::Counter& duplicate;  // COUNT was received or given up before
  metrics::Counter& no_count;   // before COUNT 0 or after the last one
  metrics::Counter& rohc_rx;    // the decompressor failed
  metrics::Counter& no_buffer;  // for a copy or a decompressed packet
  metrics::Counter& closed;     // still waited when the DRB was released

  metrics::Counter& reordering_expired;  // pdcp_rx_reordering_expired
  metrics::Counter& gap_given_up;        // pdcp_rx_gap_given_up: no memory to wait any longer
  metrics::Counter& copied;              // pdcp_rx_copied (9.3)

  // pdcp_tx_dropped{...}
  metrics::Counter& expired;   // discardTimer
  metrics::Counter& queue;     // too many SDUs in all senders
  metrics::Counter& bad_size;  // empty, or more than 9000 bytes
  metrics::Counter& rohc_tx;   // the compressor failed
  metrics::Counter& control;   // no buffer or no room in the ring for a Control PDU
};

}  // namespace gstack::ran::pdcp
