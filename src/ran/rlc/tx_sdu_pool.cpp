#include "ran/rlc/tx_sdu_pool.h"

#include "common/types.h"

namespace gstack::ran::rlc {

TxSduPool::TxSduPool(uint32_t count) : sdus_(count) {
  GSTACK_ASSERT(count > 0 && count <= kNoSdu);
  for (uint32_t i = count; i-- > 0;) {
    sdus_[i].next = free_;
    free_ = static_cast<TxSduIndex>(i);
  }
}

TxSduIndex TxSduPool::take(const RlcSdu& sdu) noexcept {
  if (free_ == kNoSdu) {
    GSTACK_ASSERT(dropped_first_ != kNoSdu && "more DL SDUs than there are blocks for them");
    drop_first();
  }
  const TxSduIndex index = free_;
  TxSdu& entry = sdus_[index];
  free_ = entry.next;
  entry.sdu = BufferPtr::adopt(sdu.sdu);
  entry.pdcp_sn = sdu.pdcp_sn;
  entry.arrival_us = sdu.arrival_us;
  entry.next = kNoSdu;
  return index;
}

void TxSduPool::put(TxSduIndex first, TxSduIndex last) noexcept {
  if (dropped_first_ == kNoSdu) {
    dropped_first_ = first;
  } else {
    sdus_[dropped_last_].next = first;
  }
  dropped_last_ = last;
  sdus_[last].next = kNoSdu;
}

void TxSduPool::drop_some(SlotPoint slot) noexcept {
  if (last_slot_ == slot) {
    return;
  }
  last_slot_ = slot;
  for (uint32_t n = 0; n < kDropsPerSlot && dropped_first_ != kNoSdu; ++n) {
    drop_first();
  }
}

void TxSduPool::drop_first() noexcept {
  const TxSduIndex index = dropped_first_;
  dropped_first_ = sdus_[index].next;
  sdus_[index].sdu.reset();
  sdus_[index].next = free_;
  free_ = index;
}

}  // namespace gstack::ran::rlc
