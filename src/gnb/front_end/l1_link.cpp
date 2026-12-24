#include "gnb/front_end/l1_link.h"

#include <cstddef>
#include <string>
#include <utility>

#include "common/time/slot_point.h"

namespace gstack::gnb {

Result<std::unique_ptr<L1Link>> L1Link::create(uint32_t slot_samples, const rt::ThreadPlan& plan) {
  const rt::ThreadSpec* const ran_slot = plan.find("ran-slot");
  const rt::ThreadSpec* const radio_tx = plan.find("radio-tx");
  if (ran_slot == nullptr || radio_tx == nullptr) {
    return Error{Errc::not_found, "the thread plan has no ran-slot or no radio-tx"};
  }
  const size_t bytes = size_t{kSampleRingSlots} * slot_samples * sizeof(cs16);
  Result<MappedRegion> rx = MappedRegion::create(bytes, plan.page_size);
  if (!rx) return rx.error();
  Result<MappedRegion> tx = MappedRegion::create(bytes, plan.page_size);
  if (!tx) return tx.error();
  return std::unique_ptr<L1Link>(new L1Link(slot_samples, ran_slot->spin_us, radio_tx->spin_us,
                                            std::move(rx).value(), std::move(tx).value()));
}

L1Link::L1Link(uint32_t slot_samples, uint32_t ran_slot_spin_us, uint32_t radio_tx_spin_us,
               MappedRegion rx_memory, MappedRegion tx_memory)
    : ran_slot(ran_slot_spin_us),
      radio_tx(radio_tx_spin_us),
      slot_samples_(slot_samples),
      rx_memory_(std::move(rx_memory)),
      tx_memory_(std::move(tx_memory)) {
  // The region is a whole number of pages, the ring a whole number of slots.
  const size_t samples = size_t{kSampleRingSlots} * slot_samples;
  rx_ = {reinterpret_cast<cs16*>(rx_memory_.bytes().data()), samples};
  tx_ = {reinterpret_cast<cs16*>(tx_memory_.bytes().data()), samples};
}

phy::L1Ports L1Link::ports(BufferPool& tb_dl, BufferPool& tb_ul, const SlotClock& clock) noexcept {
  return {.phy_ctl = phy_ctl,
          .phy_dl = phy_dl,
          .phy_ul = phy_ul,
          .ind_rx = ind_rx,
          .ind_ul = ind_ul,
          .ind_dl = ind_dl,
          .rx_chunk = rx_chunk,
          .tx_slot = tx_slot,
          .rx_samples = rx_,
          .tx_samples = tx_,
          .tb_dl = tb_dl,
          .tb_ul = tb_ul,
          .clock = clock,
          .ran_slot = ran_slot,
          .radio_tx = radio_tx,
          .running = running};
}

std::span<cs16> L1Link::at(std::span<cs16> ring, int64_t slot) const noexcept {
  return ring.subspan(slot_index(slot_point(slot)) % kSampleRingSlots * size_t{slot_samples_},
                      slot_samples_);
}

}  // namespace gstack::gnb
