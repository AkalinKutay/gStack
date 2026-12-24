#pragma once

#include "common/metrics/metrics.h"

namespace gstack::gnb {

// The metrics of platform.md 4.5 that the radio threads write.
struct FrontEndMetrics {
  metrics::Counter& slot_lost_tx = metrics::counter("slot_lost_tx");
  metrics::Counter& tx_host_late = metrics::counter("tx_host_late");
  metrics::Counter& tx_late = metrics::counter("tx_late");
  metrics::Counter& tx_underflow = metrics::counter("tx_underflow");
  metrics::Counter& tx_seq_error = metrics::counter("tx_seq_error");
  metrics::Counter& rx_overflow = metrics::counter("rx_overflow");
  metrics::Counter& rx_seq_error = metrics::counter("rx_seq_error");
  metrics::Counter& lost_samples = metrics::counter("lost_samples");
  metrics::Counter& ref_unlocked = metrics::counter("ref_unlocked");
  metrics::Counter& lo_unlocked = metrics::counter("lo_unlocked");
  metrics::Counter& dl_slot_missed = metrics::counter("dl_slot_missed");
  metrics::Counter& ind_tx_dropped = metrics::counter("ind_tx_dropped");
  metrics::Gauge& radio_state = metrics::gauge("radio_state");
  metrics::Histogram& tick_latency_us = metrics::histogram("tick_latency_us");
  metrics::Histogram& radio_tx_us = metrics::histogram("stage_us", "radio_tx");
};

}  // namespace gstack::gnb
