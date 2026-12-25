#include "phy/processor/dl_indications.h"

namespace gstack::phy {

void DlIndications::error(SlotPoint slot, const ErrorIndication& error) noexcept {
  if (ring_.free_slots() <= 1) {
    dropped_.add();
    return;
  }
  PhyIndication indication{};
  indication.type = PhyIndication::Type::Error;
  indication.slot = slot;
  indication.error = error;
  GSTACK_ASSERT(ring_.try_push(indication));
}

void DlIndications::respond(MessageId message, ErrorCode code) noexcept {
  PhyIndication indication{};
  indication.type = PhyIndication::Type::Control;
  indication.control = {.message = message, .code = code};
  // Full only if L2 sends requests without taking the answers.
  GSTACK_ASSERT(ring_.try_push(indication));
  ran_slot_.notify();
}

}  // namespace gstack::phy
