#pragma once

#include <array>
#include <cstdint>
#include <optional>

#include "common/rt/rt_path.h"
#include "common/time/slot_point.h"
#include "common/types.h"
#include "ran/api/l2.h"
#include "ran/api/types.h"

namespace gstack::ran {

// Whether the cell can reach its UEs, and what it does to get them back (ran-protocols.md 2.10,
// 2.12): PDCCH orders and the answer to a Msg3 with the C-RNTI MAC CE. Only states and times;
// RandomAccess writes the DCIs.
class UeLinks {
 public:
  enum class State : uint8_t {
    Absent,
    Up,
    TimingLost,  // timeAlignmentTimer has expired, not reported yet: the first PDCCH order is out
    Failed,      // RadioLinkFailure by Dtx or TimingAlignment: it is enough to hear the UE again
    Broken       // by RlcMaxRetx or StopCell: only a re-establishment helps
  };
  static constexpr int32_t kOrderPeriodSlots = 2 * 40;
  // From the first Msg3 that got no answer: time for the UE to give up random access and to ask for
  // the re-establishment. A PDCCH to its C-RNTI would tell it that all is well.
  static constexpr int32_t kSilenceSlots = 2 * 1200;

  State state(UeIndex ue) const noexcept { return at(ue).state; }
  // Data and MAC CEs may be scheduled.
  GSTACK_RT bool is_up(UeIndex ue) const noexcept { return at(ue).state == State::Up; }
  // An SR gets a grant.
  GSTACK_RT bool answers_sr(UeIndex ue) const noexcept {
    return at(ue).state == State::Up || at(ue).state == State::Failed;
  }

  // --- Life --------------------------------------------------------------------------------------

  GSTACK_RT void add(UeIndex ue) noexcept;
  GSTACK_RT void remove(UeIndex ue) noexcept { at(ue) = {}; }
  // QuiesceBearers with on_arrival. Until then the UE may be on its way to the new C-RNTI, so its
  // silence is no failure (9.5).
  GSTACK_RT void await_refresh(UeIndex ue, Rnti rnti) noexcept;
  // The UE has another C-RNTI and is up. by_refresh: until its first PUSCH there it may repeat the
  // Msg3, which is no sign of lost resources.
  GSTACK_RT void change_over(UeIndex ue, bool by_refresh) noexcept;
  // The C-RNTI that the UE will come with; 0: none is awaited.
  GSTACK_RT Rnti awaited(UeIndex ue) const noexcept { return at(ue).awaited; }

  // --- Failure -----------------------------------------------------------------------------------

  // RlcMaxRetx or Dtx. true: RadioLinkFailure is to be reported.
  GSTACK_RT bool fail(UeIndex ue, L2Event::RlfCause cause) noexcept;
  GSTACK_RT void lose_timing(UeIndex ue) noexcept;
  GSTACK_RT void on_cell_stopped() noexcept;
  // Every tick. Set mask of the UEs with a RadioLinkFailure by TimingAlignment.
  GSTACK_RT uint32_t advance(SlotPoint slot) noexcept;

  // The UE that has waited longest for a PDCCH order; nullopt: none is due. listening: set mask of
  // the UEs that monitor the PDCCH in the slot (2.11).
  GSTACK_RT std::optional<UeIndex> next_order(SlotPoint slot, uint32_t listening) const noexcept;
  GSTACK_RT void on_order(UeIndex ue, SlotPoint slot) noexcept;

  // --- Signs of life -----------------------------------------------------------------------------

  struct Answer {
    bool answered;   // the UE gets the grant that resolves the contention
    bool recovered;  // RadioLinkRecovered
    // UlResourcesLost: SR, CSI and SRS resources are gone in the UE (2.6)
    bool resources_lost;
  };
  // tb_ok Msg3 with the present C-RNTI of the UE. slot: of the PUSCH
  GSTACK_RT Answer on_msg3(UeIndex ue, SlotPoint slot) noexcept;
  // tb_ok PUSCH on a grant for the C-RNTI. true: RadioLinkRecovered
  GSTACK_RT bool on_pusch(UeIndex ue) noexcept;

 private:
  struct Ue {
    State state = State::Absent;
    bool arriving = false;  // changed over by a key refresh, no PUSCH since
    Rnti awaited = 0;
    std::optional<SlotPoint> first_order, last_order;  // of this loss
    std::optional<SlotPoint> silent_until;             // Broken, after a Msg3
  };

  const Ue& at(UeIndex ue) const noexcept {
    GSTACK_ASSERT(static_cast<size_t>(ue) < kMaxUe);
    return ues_[static_cast<size_t>(ue)];
  }
  Ue& at(UeIndex ue) noexcept {
    GSTACK_ASSERT(static_cast<size_t>(ue) < kMaxUe);
    return ues_[static_cast<size_t>(ue)];
  }
  static void set_up(Ue& ue) noexcept;
  static void lose(Ue& ue, State state) noexcept;

  std::array<Ue, kMaxUe> ues_{};
};

}  // namespace gstack::ran
