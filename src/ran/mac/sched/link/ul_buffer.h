#pragma once

#include <array>
#include <cstdint>

#include "common/rt/rt_path.h"
#include "common/time/slot_point.h"
#include "ran/api/types.h"
#include "ran/mac/pdu/ul_pdu.h"

namespace gstack::ran {

// What a UE still has to send, from its buffer status reports, the SDUs that arrive and the grants
// that are on the air (ran-protocols.md 2.8).
//
// A report tells what is left after the PDU that carries it (TS 38.321 V17.15.0 5.4.5), so only
// grants with a later new TB count against it, whatever order HARQ delivers them in.
class UlBuffer {
 public:
  // MAC reset, HARQ released: grants on the air are void.
  GSTACK_RT void reset() noexcept;

  // A new TB for the process
  GSTACK_RT void on_grant(uint8_t harq_id, uint32_t tb_bytes) noexcept;
  // The TB was decoded or given up; then what was in it.
  GSTACK_RT void on_done(uint8_t harq_id) noexcept;
  // false: older than the last one
  GSTACK_RT bool on_report(uint8_t harq_id, const BufferStatus& status, SlotPoint now) noexcept;
  // In Msg3 of a random access, whose grant is not in here
  GSTACK_RT void on_msg3_report(const BufferStatus& status, SlotPoint now) noexcept;
  GSTACK_RT void on_sdu(uint8_t harq_id, uint8_t lcg, uint32_t bytes, SlotPoint now) noexcept;

  // kInf32: more than the largest level of the report
  GSTACK_RT const std::array<uint32_t, kMaxLcg>& bytes() const noexcept { return bytes_; }
  // How long the LCG has had data without any of it arriving
  GSTACK_RT uint32_t wait_us(size_t lcg, SlotPoint now) const noexcept;
  // Grants on the air that the last report does not know
  GSTACK_RT uint32_t granted_bytes() const noexcept;

 private:
  void take(const BufferStatus& status, SlotPoint now) noexcept;

  struct Grant {
    uint32_t number;  // counts new TBs from 1
    uint32_t bytes;   // 0: done
  };
  std::array<Grant, kMaxHarq> grants_{};
  uint32_t last_number_ = 0;
  uint32_t reported_ = 0;  // number of the grant that carried the last report
  std::array<uint32_t, kMaxLcg> bytes_{};
  std::array<SlotPoint, kMaxLcg> since_{};
};

}  // namespace gstack::ran
