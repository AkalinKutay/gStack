#include "tests/core/fakes/fake_dia.h"

namespace gstack::core::fakes {

void FakeImsStateSink::on_ims_state(ImsState state) {
  core_.record_event("ImsStateSink.on_ims_state");
  states.push_back(state);
}

void FakeImsDeregistration::deregister(const Supi& supi, DeregReason reason) {
  core_.record_event("ImsDeregistration.deregister");
  calls.push_back({supi, reason});
}

}  // namespace gstack::core::fakes
