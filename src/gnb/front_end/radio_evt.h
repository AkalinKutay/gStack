#pragma once

#include <atomic>

#include "common/rt/rt_path.h"
#include "gnb/front_end/radio_shared.h"

namespace gstack::gnb {

// Loop of radio-evt, realtime mode only: events do not follow the sample time, so the stepped
// driver takes them itself (platform.md 3.3).
class RadioEvt {
 public:
  explicit RadioEvt(const RadioEnvironment& env) noexcept : env_(env) {}

  // Returns after 100 ms at the latest. false: the thread is to end.
  GSTACK_RT bool run_once(const std::atomic<bool>& stop) noexcept;

 private:
  static constexpr uint32_t kTimeoutMs = 100;

  RadioEnvironment env_;
};

}  // namespace gstack::gnb
