#pragma once

#include <cstdint>
#include <optional>
#include <vector>

#include "common/buffer/buffer_ptr.h"
#include "common/rt/rt_path.h"
#include "common/time/slot_point.h"
#include "ran/api/types.h"

namespace gstack::ran::rlc {

using TxSduIndex = uint16_t;
inline constexpr TxSduIndex kNoSdu = 0xFFFF;

struct TxSdu {
  BufferPtr sdu;
  uint32_t pdcp_sn = 0;
  uint32_t arrival_us = 0;
  TxSduIndex next = kNoSdu;  // the SDU behind it in its chain
};

// The DL SDUs of all bearers. One STATUS PDU or a re-establishment can set thousands of them free,
// and dropping a right costs a cache line that another CPU has written. So a chain of SDUs is put
// down in one step, and its rights are dropped later, kDropsPerSlot in a slot. 9.5 allows that: the
// late drop touches the reference count only, never the data that PDCP ciphers again.
class TxSduPool {
 public:
  // More than 40 MHz carry in SDUs of 60 bytes: 153.9e6 / 8 / 60 / 2000 = 160 in a slot.
  static constexpr uint32_t kDropsPerSlot = 256;

  // count: at least the number of blocks that hold DL SDUs, so that take() never fails: no two SDUs
  // of the bearers share a block. One that was put down may share its block with an SDU that PDCP
  // has given again after a re-establishment (9.5).
  explicit TxSduPool(uint32_t count);

  // If there is no other place, the SDU that was put down first loses its right at once.
  GSTACK_RT TxSduIndex take(const RlcSdu& sdu) noexcept;
  GSTACK_RT TxSdu& operator[](TxSduIndex index) noexcept { return sdus_[index]; }
  GSTACK_RT const TxSdu& operator[](TxSduIndex index) const noexcept { return sdus_[index]; }

  // Takes the chain from first to last back.
  GSTACK_RT void put(TxSduIndex first, TxSduIndex last) noexcept;
  // Every entity calls it in its tick; the first call in a slot does the work.
  GSTACK_RT void drop_some(SlotPoint slot) noexcept;

 private:
  void drop_first() noexcept;

  std::vector<TxSdu> sdus_;
  TxSduIndex free_ = kNoSdu;                                   // without buffer
  TxSduIndex dropped_first_ = kNoSdu, dropped_last_ = kNoSdu;  // still with buffer
  std::optional<SlotPoint> last_slot_;
};

}  // namespace gstack::ran::rlc
