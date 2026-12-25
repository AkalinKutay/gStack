#pragma once

#include <cstdint>
#include <optional>

#include "common/rt/rt_path.h"
#include "common/time/slot_point.h"
#include "ran/api/types.h"

namespace gstack::ran {

// Timing Advance Commands of one UE and the timer that both ends keep (ran-protocols.md 2.10).
class TimingAdvance {
 public:
  // The UE has the timing of a random access response. time_alignment_ms: kInf16 is infinity.
  GSTACK_RT void start(SlotPoint now, uint16_t time_alignment_ms) noexcept;
  GSTACK_RT void set_timer(uint16_t time_alignment_ms) noexcept;
  // A UE is back with its C-RNTI. It has taken the timing of the RAR only if its timer was not
  // running, and if it was, it may have expired since (TS 38.321 V17.15.0 5.2). Nobody can tell, so
  // it gets a command at once, 31 if nothing is to change: that starts its timer in any case. An
  // older command that is still in a TB does not count any more.
  GSTACK_RT void on_random_access(SlotPoint now) noexcept;

  // timing_offset_ns of a PUSCH or a PUCCH of format 2; positive: too late
  GSTACK_RT void on_offset(SlotPoint slot, int32_t offset_ns) noexcept;

  // T_A, 0-63, that the next PDU should carry; nullopt: none is needed or one is on the way.
  GSTACK_RT std::optional<uint8_t> due(SlotPoint now) const noexcept;
  // Since on_random_access() no command has arrived. Without one the UE may be unable to send, a
  // HARQ-ACK included.
  GSTACK_RT bool is_owed() const noexcept { return is_owed_; }
  // The process of the command that is on the way
  GSTACK_RT std::optional<uint8_t> carrier() const noexcept {
    return on_the_way_ ? std::optional(harq_id_) : std::nullopt;
  }
  GSTACK_RT void on_sent(SlotPoint now, uint8_t harq_id) noexcept;
  // HARQ result of a TB; ok: delivered, given_up: lost. ack_slot: UL slot of the HARQ-ACK
  GSTACK_RT void on_result(uint8_t harq_id, bool ok, bool given_up, SlotPoint ack_slot) noexcept;
  // The DL HARQ processes were released.
  GSTACK_RT void on_harq_reset() noexcept { on_the_way_ = false; }

  GSTACK_RT bool expired(SlotPoint now) const noexcept;
  GSTACK_RT float offset_ns() const noexcept { return offset_ns_; }

 private:
  uint32_t timer_slots_ = 0;  // 0: infinity
  SlotPoint started_{};       // the UE has restarted its timer then at the earliest
  float offset_ns_ = 0;
  SlotPoint measured_{};  // offsets of slots up to this one are not used or used already
  bool is_owed_ = false;
  bool on_the_way_ = false;
  uint8_t harq_id_ = 0;
  SlotPoint sent_{};
};

}  // namespace gstack::ran
