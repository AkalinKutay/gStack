#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "common/buffer/buffer_ptr.h"
#include "common/rt/rt_path.h"
#include "common/time/slot_point.h"
#include "common/types.h"
#include "phy/api/messages.h"
#include "ran/api/l2.h"
#include "ran/mac/sched/broadcast/common_pdsch.h"

namespace gstack::ran {

struct BroadcastCounters {
  uint64_t pages_late = 0;    // the paging frame was over, or has no paging occasion
  uint64_t pages_unsent = 0;  // no room in the paging occasion, or too many pages waited
  uint64_t si_unsent = 0;     // SIB1 slots and SI windows without the message
  uint64_t no_block = 0;      // tb_dl was empty
};

// SSB, SIB1, SI messages, paging and Short Messages (ran-protocols.md 2.5, 6.1): the first three
// steps of the DL order in 2.4. The messages come encoded from ran-cp. Nothing is repeated if a
// slot was not on the air (2.3).
class Broadcast {
 public:
  Broadcast(const CellLayout& layout, CommonPdsch& pdsch, PdcchAllocator& pdcch) noexcept;
  Broadcast(const Broadcast&) = delete;
  Broadcast& operator=(const Broadcast&) = delete;

  // --- Commands; the right to the buffer is taken over -------------------------------------------

  GSTACK_RT void set_mib(uint32_t mib) noexcept { mib_ = mib; }
  GSTACK_RT uint32_t mib() const noexcept { return mib_; }
  // A message without block takes the SI message off the air. With at_next_period UEs hear of it
  // for at least one paging cycle, so that each has had its paging occasion, and up to the end of a
  // modification period; then the content changes. While the cell is stopped it changes at once.
  GSTACK_RT void set_system_info(const L2Command::SystemInfo& info) noexcept;
  GSTACK_RT void page(const L2Command::PagingMessage& page) noexcept;
  // After the ControlResponse to Stop: pages are dropped, announced content is in force.
  GSTACK_RT void on_stopped() noexcept;

  // --- The tick ----------------------------------------------------------------------------------

  // For every slot with DL symbols, before anything else is scheduled in it.
  GSTACK_RT void schedule(SlotPoint slot, phy::DlSlotRequest& request) noexcept;

  const BroadcastCounters& counters() const noexcept { return counters_; }

 private:
  // SIB1 and as many SI messages as schedulingInfoList can have, maxSI-Message of TS 38.331
  // V17.18.0 6.4
  static constexpr size_t kMaxMessages = 1 + 32;
  static constexpr size_t kMaxPages = 8;  // ran-cp writes them two frames ahead

  struct Message {
    BufferPtr sdu;
    uint16_t period_frames = 0, window_slots = 0;
  };
  struct Window {  // of an SI message; the last one that has begun
    std::optional<SlotPoint> start;
    bool sent = false;
  };
  struct Page {
    uint16_t sfn = 0;
    BufferPtr pcch;
  };
  struct Change {  // Short Messages in [notify_from, at), the new content from `at` on
    SlotPoint notify_from, at;
  };

  void apply_change() noexcept;
  template <class Predicate>
  uint64_t drop_pages(Predicate is_over) noexcept;
  void send_sib1(SlotPoint slot, phy::DlSlotRequest& request) noexcept;
  void send_si(SlotPoint slot, phy::DlSlotRequest& request) noexcept;
  void send_paging(SlotPoint slot, phy::DlSlotRequest& request) noexcept;
  bool send_si_message(const CommonPdsch::Plan& plan, const PdcchPlace& place, bool other_si,
                       const BufferPtr& sdu, phy::DlSlotRequest& request) noexcept;
  BufferPtr padded_block(uint32_t tb_bytes, std::span<const uint8_t> message) noexcept;

  const CellLayout& layout_;
  CommonPdsch& pdsch_;
  PdcchAllocator& pdcch_;
  BroadcastCounters counters_;

  uint32_t mib_;
  std::array<Message, kMaxMessages> messages_;  // by index: SIB1, then the SI messages
  std::array<std::optional<Message>, kMaxMessages> announced_;
  std::array<Window, kMaxMessages> windows_;
  std::optional<Change> change_;
  std::optional<SlotPoint> next_slot_;      // to schedule; nullopt: the cell does not run
  std::optional<SlotPoint> short_message_;  // last frame, slot 0, that had one
  std::array<Page, kMaxPages> pages_;       // in the order of arrival
  size_t n_pages_ = 0;
};

}  // namespace gstack::ran
