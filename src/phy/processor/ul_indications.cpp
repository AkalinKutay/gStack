#include "phy/processor/ul_indications.h"

namespace gstack::phy {

void UlIndications::uci(SlotPoint slot, const UciEntry& entry) noexcept {
  PhyIndication indication{};
  indication.type = PhyIndication::Type::Uci;
  indication.slot = slot;
  indication.uci = entry;
  push(indication);
}

void UlIndications::crc(SlotPoint slot, const CrcEntry& entry) noexcept {
  PhyIndication indication{};
  indication.type = PhyIndication::Type::Crc;
  indication.slot = slot;
  indication.crc = entry;
  push(indication);
}

void UlIndications::crc_and_data(SlotPoint slot, const CrcEntry& entry, BufferRef tb) noexcept {
  GSTACK_ASSERT(ring_.free_slots() >= 2);
  crc(slot, entry);
  PhyIndication indication{};
  indication.type = PhyIndication::Type::RxData;
  indication.slot = slot;
  indication.rx_data = {
      .handle = entry.handle, .rnti = entry.rnti, .harq_id = entry.harq_id, .tb = tb};
  push(indication);
}

void UlIndications::error(SlotPoint slot, ErrorCode code, const PuschPdu& pdu) noexcept {
  error(slot, {.message = MessageId::UlTti,
               .code = code,
               .pdu_type = PduType::Pusch,
               .rnti = pdu.rnti,
               .pdu = pdu.handle});
}

void UlIndications::error(SlotPoint slot, ErrorCode code, const PucchPdu& pdu) noexcept {
  error(slot, {.message = MessageId::UlTti,
               .code = code,
               .pdu_type = PduType::Pucch,
               .rnti = pdu.rnti,
               .pdu = pdu.handle});
}

void UlIndications::error(SlotPoint slot, const ErrorIndication& entry) noexcept {
  PhyIndication indication{};
  indication.type = PhyIndication::Type::Error;
  indication.slot = slot;
  indication.error = entry;
  push(indication);
}

void UlIndications::push(const PhyIndication& indication) noexcept {
  GSTACK_ASSERT(ring_.try_push(indication));
}

}  // namespace gstack::phy
