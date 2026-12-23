#pragma once

#include <vector>

#include "core/dia/api.h"
#include "tests/core/fakes/fake_core.h"

namespace gstack::core::fakes {

// AMF, SMF, PCF or HSS function for tests of dia.
class FakeImsStateSink final : public ImsStateSink {
 public:
  explicit FakeImsStateSink(FakeCore& core) : core_(core) {}
  void on_ims_state(ImsState state) override;

  std::vector<ImsState> states;

 private:
  FakeCore& core_;
};

// dia for tests of the SMF.
class FakeImsDeregistration final : public ImsDeregistration {
 public:
  struct Call {
    Supi supi;
    DeregReason reason = DeregReason::ims_session_released;
  };

  explicit FakeImsDeregistration(FakeCore& core) : core_(core) {}
  void deregister(const Supi& supi, DeregReason reason) override;

  std::vector<Call> calls;

 private:
  FakeCore& core_;
};

}  // namespace gstack::core::fakes
