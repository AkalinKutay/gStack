#pragma once

#include <array>
#include <cstdint>
#include <optional>

#include "common/rt/rt_path.h"
#include "common/time/slot_point.h"
#include "common/types.h"
#include "phy/api/messages.h"
#include "ran/api/types.h"
#include "ran/api/ue_config.h"
#include "ran/mac/harq/harq.h"
#include "ran/mac/sched/grid/cell_layout.h"
#include "ran/mac/sched/grid/ul_grid.h"
#include "ran/mac/sched/pucch/codebook.h"

namespace gstack::ran {

struct AckPlace {  // where the HARQ-ACK of a PDSCH goes, with the fields of its DCI
  SlotPoint ul_slot{};
  uint8_t pucch_resource = 0;  // PUCCH resource indicator
  uint8_t harq_timing = 0;     // the same in 1_0 and 1_1: dl-DataToUL-ACK is {1 ... 8} (2.2)
  uint8_t dai = 0;             // counter DAI - 1; reserved in a DCI for a TC-RNTI
  // For add_*()
  uint8_t initial_cyclic_shift = 0;
  PucchShape shape{};
  // Common resources only: where the UE sends instead if it has its PUCCH-Config already
  std::optional<PucchShape> own_shape = std::nullopt;
};

// UCI of all UEs (ran-protocols.md 2.13): which PUCCH resources SR, CSI and HARQ-ACK have in the
// coming slots, and what every UE sends in a UL slot. A UE sends one PUCCH or one PUSCH in a slot,
// with all its UCI in it.
class PucchAllocator {
 public:
  PucchAllocator(const CellLayout& layout, UlGrid& grid, Harq& harq) noexcept;
  PucchAllocator(const PucchAllocator&) = delete;
  PucchAllocator& operator=(const PucchAllocator&) = delete;

  // At the start of every tick, after the results of L1 and the commands: the slot to schedule.
  // Advances the UlGrid, too, and enters the SR and CSI occasions of the slot that comes into it.
  GSTACK_RT void advance(SlotPoint slot) noexcept;

  // --- UEs -------------------------------------------------------------------------------------

  // AddUe, ActivateConfig: prepared = nullptr. ReconfigureUe: SR and CSI of both are served, HARQ-
  // ACK goes by the active one. Both must stay readable until the next call. An occasion whose
  // place is taken already, or with a PUSCH of another UE in the PUCCH band (2.2), is left out.
  // That only happens in the slots right after a change. Until ActivateConfig nobody knows whether
  // the UE has the CSI reports of either one, and they decide on the resource set of a HARQ-ACK
  // (TS 38.213 V17.14.0 9.2.5.2) and on the REs of a PUSCH. So the UE gets neither a HARQ-ACK nor a
  // PUSCH in a slot with one of them. The SR bit comes before the CSI, so if only one of the
  // configurations has an SR in the slot, the CQI is in doubt (UciResult::cqi_in_doubt).
  GSTACK_RT void set_ue(UeIndex ue, const UeL2Config& active, const UeL2Config* prepared) noexcept;
  // The UE has given up SR, CSI and SRS (2.6, 2.10); its resources for HARQ-ACK stay. set_ue() with
  // the next configuration brings them back.
  GSTACK_RT void release_periodic(UeIndex ue) noexcept;
  GSTACK_RT void remove_ue(UeIndex ue) noexcept;
  // Whether a DCI 0_1 may be used: only with an SRS resource (txConfig codebook, phy.md 3.3). The
  // scheduler checks UeSchedState.fallback_only as well.
  GSTACK_RT bool has_srs(UeIndex ue) const noexcept;

  // --- HARQ-ACK of a PDSCH in dl_slot ----------------------------------------------------------

  // nullopt: the PDSCH must not be scheduled. There is no resource on which an answer without this
  // DCI could be told from one with it (see is_apart()), or the CSI is in doubt (see set_ue()), or
  // the UE has a PUSCH in the slot of the HARQ-ACK already: after that grant TS 38.213 V17.14.0 9
  // allows no other PDSCH for the slot. So DL comes before UL in a tick, and a UL grant long before
  // its slot costs the UE the DL slots in between that would be acknowledged there.
  GSTACK_RT std::optional<AckPlace> find_ack(UeIndex ue, SlotPoint dl_slot) const noexcept;
  // After start_dl() or repeat_dl()
  GSTACK_RT void add_ack(UeIndex ue, const AckPlace& place, uint8_t harq_id) noexcept;
  // The same for a UE without PUCCH-Config (Msg4), with the common resources. first_cce: of the DCI
  // in CORESET 0. entity: of the UE after AddUe, of the random access for an RRCReject.
  // configured: the UE may have applied its RRCSetup by now, or not. Then it would answer to a Msg4
  // that is repeated by its own configuration (TS 38.213 V17.14.0 9.2.1), so its resource with the
  // same indicator is kept free, too, although nobody listens there; and not in a slot with an SR
  // or CSI of the UE: they would go into that PUCCH (9.2.5) and the gNB would never hear the SR.
  GSTACK_RT std::optional<AckPlace> find_common_ack(
      SlotPoint dl_slot, uint8_t first_cce,
      std::optional<UeIndex> configured = std::nullopt) const noexcept;
  GSTACK_RT void add_common_ack(HarqEntity& entity, const AckPlace& place,
                                uint8_t harq_id) noexcept;
  // Whether the UE has a HARQ-ACK on a common resource in the slot, whoever has added it. Then
  // find_ack() and UlGrid::pusch_free() have nothing for it there.
  GSTACK_RT bool has_common_ack(UeIndex ue, SlotPoint ul_slot) const noexcept;

  // Dci01.dai of a grant for the slot
  GSTACK_RT uint8_t ul_dai(UeIndex ue, SlotPoint ul_slot) const noexcept;

  // --- The request -----------------------------------------------------------------------------

  // For every slot with UL symbols, once, in the tick that sends its UlTtiRequest. Writes slot,
  // pusch in the order of 2.4 with its UCI, pusch_due, pucch and harq_release; not prach.
  GSTACK_RT void build(SlotPoint ul_slot, phy::UlTtiRequest& request) noexcept;

 private:
  struct Ack {
    uint8_t harq_id;
    uint8_t pucch_resource;
    uint8_t k1;
    // No earlier DCI and no CSI of the UE leads to this resource: what comes there proves that the
    // UE has received the DCI.
    bool has_own_place;
    uint8_t held;  // its resource: place in AckPlan.held
    uint32_t seq;
  };
  struct AckPlan {  // of one UE for one UL slot
    uint32_t life = 0;
    // The resource set of a DCI depends on them, so they stay as they were at the first DCI.
    bool sr = false, csi = false;
    StaticVector<Ack, kMaxAcks> acks;  // in the order of the DCIs
    // The resources of all DCIs. They stay taken: if the UE misses the last DCI, or that slot is
    // not on the air, it sends by the DCI before.
    StaticVector<PucchShape, kMaxAcks> held;
  };
  struct CommonAck {
    HarqEntity* entity;
    uint32_t life;
    uint8_t harq_id;
    uint32_t seq;
    uint8_t initial_cyclic_shift;
    PucchShape shape;
  };
  struct Occasions {  // of an SR or CSI resource
    bool enabled;
    uint16_t period_slots, offset_slots;
    uint8_t initial_cyclic_shift;
    PucchShape shape;
    friend constexpr bool operator==(const Occasions&, const Occasions&) = default;
  };
  // Of the active and the prepared configuration, in any order; equal ones once
  using OccasionPair = std::array<Occasions, 2>;
  struct Ue {
    const UeL2Config* config;  // the active one; nullptr: there is no such UE
    bool has_periodic;
    OccasionPair sr, csi;
    OccasionPair doubtful_sr, doubtful_csi;  // that the UE may have or not
  };
  using UeMasks = std::array<uint32_t, 2>;  // by place in the OccasionPair
  // Default values and not slots_{}, which makes the compiler write down every plan.
  struct Slot {
    UeMasks sr{}, csi{};   // UEs with an occasion
    uint32_t planned = 0;  // UEs with an entry in plans
    StaticVector<CommonAck, kMaxCommonAcks> common;
    std::array<AckPlan, kMaxUe> plans;
  };
  struct Uci {
    bool sr = false, csi = false;
    bool sr_in_doubt = false;  // see UlExpectation
    uint8_t harq_bits = 0;
    uint8_t pucch_resource = 0;  // of the last DCI that the UE has received
    StaticVector<AckBit, kMaxAcks> acks;
  };

  Slot& at(SlotPoint slot) noexcept { return slots_[grid_place(slot)]; }
  const Slot& at(SlotPoint slot) const noexcept { return slots_[grid_place(slot)]; }
  // nullptr: no HARQ-ACK of the UE is due in the slot
  const AckPlan* plan_of(SlotPoint slot, size_t ue) const noexcept;
  bool has_room(SlotPoint slot, uint32_t ue_bit) const noexcept;
  bool is_csi_place(SlotPoint slot, size_t ue, const PucchShape& shape) const noexcept;
  // On this resource, HARQ-ACK of n_bits: whether the gNB can tell what the UE sends there when it
  // has missed DCIs from what it sends when it has not.
  bool is_apart(SlotPoint ul_slot, size_t ue, const PucchResource& resource, uint32_t n_bits,
                bool sr, bool csi) const noexcept;
  bool is_sr_in_doubt(SlotPoint slot, size_t ue) const noexcept;
  bool is_csi_in_doubt(SlotPoint slot, size_t ue) const noexcept;
  void mark_doubt(SlotPoint slot, size_t ue) noexcept;

  void update(size_t ue, OccasionPair Ue::*pair, UeMasks Slot::*masks,
              const OccasionPair& wanted) noexcept;
  // i: place in the pair and in the masks
  void enter(SlotPoint slot, size_t ue, OccasionPair Ue::*pair, UeMasks Slot::*masks,
             size_t i) noexcept;
  void leave(SlotPoint slot, size_t ue, OccasionPair Ue::*pair, UeMasks Slot::*masks,
             size_t i) noexcept;
  bool shares_place(SlotPoint slot, size_t ue, OccasionPair Ue::*pair, UeMasks Slot::*masks,
                    size_t i) const noexcept;
  template <class Visit>
  void for_each_slot(Visit visit) noexcept {
    for (size_t i = 0; i < kGridSlots; ++i) visit(now_ + static_cast<int32_t>(i));
  }

  enum class Channel : uint8_t { Pucch, Pusch };  // a PUSCH with HARQ-ACK has a UL DAI
  Uci uci_of(SlotPoint slot, size_t ue, Channel channel) const noexcept;
  void build_pusch(SlotPoint ul_slot, phy::UlTtiRequest& request, uint32_t& served) noexcept;
  void build_common(SlotPoint ul_slot, phy::UlTtiRequest& request, uint32_t& served) noexcept;
  void build_pucch(SlotPoint ul_slot, size_t ue, phy::UlTtiRequest& request) noexcept;
  void send(SlotPoint ul_slot, HarqEntity& entity, const Uci& uci, phy::PucchPdu pdu,
            phy::UlTtiRequest& request) noexcept;

  const CellLayout& layout_;
  UlGrid& grid_;
  Harq& harq_;
  SlotPoint now_{};  // the grid starts here
  std::array<Ue, kMaxUe> ues_{};
  std::array<Slot, kGridSlots> slots_;
};

}  // namespace gstack::ran
