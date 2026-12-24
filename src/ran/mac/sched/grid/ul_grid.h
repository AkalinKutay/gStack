#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>

#include "common/rt/rt_path.h"
#include "common/time/slot_point.h"
#include "common/types.h"
#include "phy/api/messages.h"
#include "ran/mac/harq/harq_entity.h"
#include "ran/mac/sched/grid/cell_layout.h"
#include "ran/mac/sched/grid/rb_mask.h"

namespace gstack::ran {

struct PuschGrant {
  // The order in UlTtiRequest.pusch, which is that of decoding (2.4). A PUSCH with UCI comes
  // directly after Msg3, whatever it is.
  enum class Rank : uint8_t { Msg3, Repetition, NewData } rank;
  HarqEntity* entity;    // after start_ul() or repeat_ul() for pdu.harq_id
  SlotPoint granted_in;  // DL slot of the DCI or RAR
  bool has_dai;          // DCI 0_1, with PucchAllocator::ul_dai() in it
  uint8_t n_cb;
  phy::PuschPdu pdu;  // PucchAllocator::build() writes handle and uci
  // Written by add_pusch(): the grant is void when the process is not the same any more.
  uint32_t life, ul_seq;

  GSTACK_RT bool is_valid() const noexcept {
    return life == entity->life() && ul_seq == entity->ul_seq(pdu.harq_id);
  }
};

// Places of PUCCH format 0 and 2 on the RBs of the PUCCH band: one or two symbols, the second one
// in the second hop. For format 0 the 12 cyclic shifts of an RB are shared out.
struct PucchShape {
  uint16_t first_hop_rb, second_hop_rb;
  uint8_t n_rb;
  uint8_t start_symbol, n_symbols;
  uint16_t shifts;  // bit = cyclic shift; kAllShifts: the RBs belong to one UE
  friend constexpr bool operator==(const PucchShape&, const PucchShape&) = default;
};
inline constexpr uint16_t kAllShifts = 0xFFF;
inline constexpr size_t kMaxCommonAcks = 6;  // common resources in a slot (2.13)

// UL for kGridSlots slots from the one that is scheduled: PUSCH by PRB, PUCCH in the band at the
// edges of the carrier by PRB, symbol and cyclic shift, and the load of the LDPC decoder.
//
// PUCCH comes first (2.13): PUSCH gets the band only in a slot where nobody but the scheduled UE
// has a PUCCH and no later DL slot can add a HARQ-ACK. So a PUSCH never takes the place of a
// HARQ-ACK, and grants in the last DL slots for a UL slot are the ones that can use all RBs.
class UlGrid {
 public:
  // max_cb_per_slot: MacConfig.ul_max_cb_per_slot
  UlGrid(const CellLayout& layout, uint8_t max_cb_per_slot) noexcept
      : layout_(layout), max_cb_(max_cb_per_slot) {}
  UlGrid(const UlGrid&) = delete;
  UlGrid& operator=(const UlGrid&) = delete;

  // --- PUSCH -----------------------------------------------------------------------------------

  // PRBs for a PUSCH of the UE that is granted in dl_slot; none if the slot has 8 PUSCHs, one of
  // this UE already, or if its UCI cannot go on a PUSCH there (has_common_ack(), csi_in_doubt).
  // entity: of the UE, or of the random access for Msg3. has_ul_dai: false for DCI 0_0. Then the UE
  // sends as many HARQ-ACK bits as it has received DCIs for (TS 38.213 V17.14.0 9.1.3.2), and the
  // gNB could not see that one is missing: none in a slot with a HARQ-ACK of the UE. The other way
  // round, find_ack() has nothing in the slot of a PUSCH.
  GSTACK_RT RbMask pusch_free(SlotPoint ul_slot, const HarqEntity& entity, SlotPoint dl_slot,
                              bool has_ul_dai = true) const noexcept;
  GSTACK_RT uint32_t cb_left(SlotPoint ul_slot) const noexcept;  // code blocks up to the limit
  // The RBs must be free and the code blocks within the limit.
  GSTACK_RT void add_pusch(SlotPoint ul_slot, const PuschGrant& grant) noexcept;
  // The PUSCH of the UE in the slot; nullptr: it has none.
  GSTACK_RT const PuschGrant* pusch_of(SlotPoint ul_slot, const HarqEntity& entity) const noexcept;
  GSTACK_RT std::span<const PuschGrant> pusch_in(SlotPoint ul_slot) const noexcept;

  // --- For PucchAllocator ----------------------------------------------------------------------

  // At the start of every tick; returns whether everything was cleared (a gap in the slots).
  GSTACK_RT bool advance(SlotPoint slot) noexcept;
  GSTACK_RT bool is_pucch_free(SlotPoint ul_slot, const PucchShape& shape) const noexcept;
  // Whether a PUSCH was granted there because nobody had a PUCCH in the slot
  GSTACK_RT bool has_pusch_in_band(SlotPoint ul_slot) const noexcept;
  GSTACK_RT void add_pucch(SlotPoint ul_slot, const PucchShape& shape) noexcept;
  GSTACK_RT void remove_pucch(SlotPoint ul_slot, const PucchShape& shape) noexcept;
  // Who has a PUCCH in the slot: UEs by index, and a number of others
  struct PucchUsers {
    uint32_t ues;
    uint32_t csi_in_doubt;  // UEs that may have a CSI report in the slot or not
    uint8_t others;
  };
  // The UE has a HARQ-ACK on its own resources in the slot; void after a MAC reset.
  GSTACK_RT void add_ack(SlotPoint ul_slot, const HarqEntity& entity) noexcept;
  GSTACK_RT bool has_ack(SlotPoint ul_slot, const HarqEntity& entity) const noexcept;
  // HARQ-ACK of the process on a common PUCCH resource: the entity gets no PUSCH in the slot, since
  // the UE would send the bit on that one (TS 38.213 V17.14.0 9). Void as soon as the TB is not
  // the same any more or its DL slot was not on the air.
  GSTACK_RT void add_common_ack(SlotPoint ul_slot, const HarqEntity& entity,
                                uint8_t harq_id) noexcept;
  GSTACK_RT bool has_common_ack(SlotPoint ul_slot, const HarqEntity& entity) const noexcept;
  GSTACK_RT PucchUsers& pucch_users(SlotPoint ul_slot) noexcept { return at(ul_slot).users; }
  GSTACK_RT const PucchUsers& pucch_users(SlotPoint ul_slot) const noexcept {
    return at(ul_slot).users;
  }

 private:
  using Band = std::array<std::array<uint16_t, kSymbolsPerSlot>, size_t{2} * kPucchBandRbs>;
  struct CommonAck {
    const HarqEntity* entity;
    uint32_t life, dl_seq;
    uint8_t harq_id;
  };
  struct Slot {
    RbMask pusch;
    Band shifts;  // used ones, by RB of the band and symbol
    PucchUsers users;
    uint32_t n_cb;
    StaticVector<PuschGrant, phy::kMaxPusch> grants;
    StaticVector<CommonAck, kMaxCommonAcks> common_acks;
    uint32_t acks;  // UEs with a HARQ-ACK on their own resources, and their life()
    std::array<uint32_t, kMaxUe> ack_life;
  };

  const Slot& at(SlotPoint slot) const noexcept;
  Slot& at(SlotPoint slot) noexcept;
  static void clear(Slot& slot) noexcept;
  size_t band_row(size_t rb) const noexcept;
  template <class Visit>
  bool for_each_rb(const PucchShape& shape, Visit visit) const noexcept;

  const CellLayout& layout_;
  uint32_t max_cb_;
  bool started_ = false;
  SlotPoint now_{};
  std::array<Slot, kGridSlots> slots_{};
};

// --- Order of the UL grants (2.2) --------------------------------------------------------------

struct UlOpportunity {
  SlotPoint ul_slot;
  TimeAlloc alloc;
  // Value of the field: place in CellConfig.pusch_alloc for DCI 0_0, in UeL2Config.pusch.alloc for
  // 0_1 (TS 38.214 V17.16.0 Table 6.1.2.1.1-1). kNoRow: not in that list.
  uint8_t field_0_0, field_0_1;
  bool last;  // no later DL slot can grant a PUSCH in this UL slot
};

// The only UL slot that a DCI of dl_slot may grant to the UE; nullopt: none. A UE gets one grant in
// a DL slot, and its UL slots in their order. As long as its PUSCH one TDD period before has no
// result, the slot is kept for the repetition, until the last DL slot that can grant it.
// ue: nullptr if it has no configuration yet
// ul_slots: the only UL slots to look at, bit grid_place(slot): a UE that gets DCI 0_0 only has its
// PUSCHs and its HARQ-ACKs in different ones
GSTACK_RT std::optional<UlOpportunity> next_ul_slot(const CellLayout& layout,
                                                    const HarqEntity& entity, SlotPoint dl_slot,
                                                    const UeL2Config* ue,
                                                    uint64_t ul_slots = ~uint64_t{0}) noexcept;
static_assert(kGridSlots <= 64);

}  // namespace gstack::ran
