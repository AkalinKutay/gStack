#include "gnb/front_end/radio_evt.h"

namespace gstack::gnb {

using radio::RadioEventType;

void forward_event(const radio::RadioEvent& event, const RadioEnvironment& env) noexcept {
  FrontEndMetrics& metrics = env.metrics;
  switch (event.type) {
    case RadioEventType::tx_late:
      metrics.tx_late.add();
      break;
    case RadioEventType::tx_underflow:
      metrics.tx_underflow.add();
      break;
    case RadioEventType::tx_sequence_error:
      metrics.tx_seq_error.add();
      break;
    case RadioEventType::rx_overflow:
      metrics.rx_overflow.add();
      break;
    case RadioEventType::rx_sequence_error:
      metrics.rx_seq_error.add();
      return;  // the samples are missing in receive() as well
    case RadioEventType::ref_unlocked:
      metrics.ref_unlocked.add();
      return;
    case RadioEventType::lo_unlocked:
      metrics.lo_unlocked.add();
      return;
    case RadioEventType::burst_ack:
      return;
  }
  static_cast<void>(env.shared.events.try_push(event));
}

bool RadioEvt::run_once(const std::atomic<bool>& stop) noexcept {
  if (stop.load(std::memory_order_acquire)) return false;
  if (radio::RadioEvent event{}; env_.radio.wait_event(event, kTimeoutMs)) {
    forward_event(event, env_);
  }
  return true;
}

}  // namespace gstack::gnb
