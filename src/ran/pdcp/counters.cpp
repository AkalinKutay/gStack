#include "ran/pdcp/counters.h"

#include <string>
#include <string_view>

namespace gstack::ran::pdcp {
namespace {

metrics::Counter& counter(PdcpSide side, std::string_view name, std::string_view label = {}) {
  return metrics::counter((side == PdcpSide::Ue ? "ue_pdcp_" : "pdcp_") + std::string(name), label);
}

}  // namespace

Counters::Counters(PdcpSide side)
    : stale(counter(side, "rx_dropped", "stale")),
      malformed(counter(side, "rx_dropped", "malformed")),
      integrity(counter(side, "rx_dropped", "integrity")),
      duplicate(counter(side, "rx_dropped", "duplicate")),
      no_count(counter(side, "rx_dropped", "no_count")),
      rohc_rx(counter(side, "rx_dropped", "rohc")),
      no_buffer(counter(side, "rx_dropped", "no_buffer")),
      closed(counter(side, "rx_dropped", "closed")),
      reordering_expired(counter(side, "rx_reordering_expired")),
      gap_given_up(counter(side, "rx_gap_given_up")),
      copied(counter(side, "rx_copied")),
      expired(counter(side, "tx_dropped", "expired")),
      queue(counter(side, "tx_dropped", "queue")),
      bad_size(counter(side, "tx_dropped", "bad_size")),
      rohc_tx(counter(side, "tx_dropped", "rohc")),
      control(counter(side, "tx_dropped", "control")) {}

}  // namespace gstack::ran::pdcp
