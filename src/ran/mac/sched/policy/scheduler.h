#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "common/rt/rt_path.h"
#include "common/time/slot_point.h"
#include "common/types.h"
#include "phy/api/messages.h"
#include "ran/api/config.h"
#include "ran/api/interfaces.h"
#include "ran/api/types.h"
#include "ran/api/ue_config.h"
#include "ran/mac/dci/dci_sizes.h"
#include "ran/mac/harq/harq.h"
#include "ran/mac/pdu/ul_pdu.h"
#include "ran/mac/sched/grid/cell_layout.h"
#include "ran/mac/sched/grid/dl_grid.h"
#include "ran/mac/sched/grid/ul_grid.h"
#include "ran/mac/sched/link/timing_advance.h"
#include "ran/mac/sched/link/ue_link.h"
#include "ran/mac/sched/link/ul_buffer.h"
#include "ran/mac/sched/pdcch/pdcch_allocator.h"
#include "ran/mac/sched/policy/tb_shape.h"
#include "ran/mac/sched/policy/token_bucket.h"
#include "ran/mac/sched/policy/traffic.h"
#include "ran/mac/sched/pucch/pucch_allocator.h"
#include "ran/mac/tables/tbs.h"

// DL and UL of the connected UEs, slot by slot (ran-protocols.md 2.4). Who is served, and in what
// order, is the business of an ISchedulerPolicy; here the order becomes MCS, RBs, DCIs and PDUs.
//
// In every tick, after the results of L1 and the commands:
//   DlGrid::advance(), PucchAllocator::advance()
//   the queues of RLC into channels(), then begin_slot()
//   broadcast
//   hold_ul_places(), for the keep_free of random access
//   DL of random access; schedule_dl(), and a MAC PDU for each DlTb
//   repetitions of Msg3; schedule_ul()
//   PucchAllocator::build()
namespace gstack::ran {

// A PDSCH that waits for its TxTb. New data: the caller builds the MAC PDU, with the Timing Advance
// Command first, and gives it to HarqEntity::set_dl_block(). A repetition uses the block again.
struct DlTb {
  UeIndex ue{};
  uint8_t harq_id = 0;
  bool new_data = false;
  uint16_t pdu_index = 0;  // the place in dl_tti.pdsch
  uint32_t bytes = 0;
  std::optional<uint8_t> t_a;
};
using DlTbs = StaticVector<DlTb, phy::kMaxPdsch>;

// What a UE may get (2.12)
enum class Service : uint8_t {
  Full,
  RequestsOnly,  // Dtx, TimingAlignment: a grant that answers a scheduling request
  None           // RlcMaxRetx, after StopCell
};

class Scheduler {
 public:
  struct Parts {
    const CellLayout& layout;
    const MacConfig& mac;
    const TbsTable& tbs;
    Harq& harq;
    DlGrid& dl_grid;
    UlGrid& ul_grid;
    PdcchAllocator& pdcch;
    PucchAllocator& pucch;
  };
  Scheduler(const Parts& parts, ISchedulerPolicy& policy) noexcept;
  Scheduler(const Scheduler&) = delete;
  Scheduler& operator=(const Scheduler&) = delete;

  // --- UEs. The caller keeps HarqEntity, PdcchAllocator and PucchAllocator up to date first. -----

  // Starts with fallback DCIs only and with the DL of all channels open. config must stay readable
  // until the next set_config().
  GSTACK_RT void add_ue(UeKey ue, const UeL2Config& config, SlotPoint now) noexcept;
  // ReconfigureUe: the active configuration again, fallback_only = true. ActivateConfig: the new
  // one, false. A channel that is new starts with its DL closed.
  GSTACK_RT void set_config(UeIndex ue, const UeL2Config& config, bool fallback_only) noexcept;
  // The UE has started a re-establishment, so it has reset its MAC and released spCellConfig
  // (TS 38.331 V17.18.0 5.3.7.2). Until set_config() with fallback_only = false it knows only what
  // SIB1 tells: DCI 0_0 and 1_0, the common PUCCH resources, one HARQ-ACK bit in a slot, the PCI
  // for the DMRS, and nothing of the CSI-RS, whose slots therefore have no PDSCH for it. After
  // HarqEntity::reset() and PucchAllocator::remove_ue().
  GSTACK_RT void release_config(UeIndex ue, SlotPoint now) noexcept;
  GSTACK_RT void remove_ue(UeIndex ue) noexcept;
  GSTACK_RT void set_service(UeIndex ue, Service service) noexcept;
  // The UL processes of the UE were released, because its timeAlignmentTimer has expired (2.10):
  // what was granted is void. DL TBs without a HARQ-ACK stay, wait while the service is not Full,
  // and are the first that the UE gets when it is back.
  GSTACK_RT void on_ul_released(UeIndex ue) noexcept;
  // After HarqEntity::release_all() or reset(): the DL TBs are gone, too.
  GSTACK_RT void on_harq_reset(UeIndex ue) noexcept;
  // Msg3 with the C-RNTI MAC CE that is to be answered (2.6), after RandomAccess::on_msg3(), which
  // has released UL process 0 of the UE. Only a grant for a new transmission ends the random access
  // (TS 38.321 V17.15.0 5.1.5), so it comes at once and before any repetition. control: the other
  // CEs of Msg3
  GSTACK_RT void on_random_access(UeIndex ue, const UlControl& control, SlotPoint now) noexcept;

  // The DL queues, which the caller fills in before begin_slot(): dl_open, pending_bytes and
  // head_wait_us.
  GSTACK_RT std::span<LcSchedState> channels(UeIndex ue) noexcept;
  GSTACK_RT const UeSchedState& state(UeIndex ue) const noexcept;
  GSTACK_RT const UeLink& link(UeIndex ue) const noexcept;

  // --- What comes from the UEs -------------------------------------------------------------------

  // After Harq::on_crc() and Harq::on_uci(), for the results that belong to a UE
  GSTACK_RT void on_crc(const CrcResult& result, const phy::CrcEntry& crc) noexcept;
  GSTACK_RT void on_uci(const UciResult& result, const phy::UciEntry& uci) noexcept;
  // A MAC PDU of the UE; slot: of the PUSCH
  GSTACK_RT void on_ul_control(UeIndex ue, uint8_t harq_id, SlotPoint slot,
                               const UlControl& control) noexcept;
  GSTACK_RT void on_ul_sdu(UeIndex ue, uint8_t harq_id, Lcid lcid, uint32_t bytes) noexcept;
  // An SDU that went into a DL PDU
  GSTACK_RT void on_dl_sdu(UeIndex ue, Lcid lcid, uint32_t bytes) noexcept;
  // There was no buffer for the TB of the process, so the PDU has nothing but padding. A Timing
  // Advance Command that it should have had is still to be sent (2.10).
  GSTACK_RT void on_dl_block_missing(UeIndex ue, uint8_t harq_id) noexcept;

  // --- The tick ----------------------------------------------------------------------------------

  GSTACK_RT void begin_slot(SlotPoint slot) noexcept;
  // DL comes before UL in a tick, but the slot may be the last one that can grant a UL slot. Finds
  // the CCEs for the grants, up to half of the CORESET or one DCI if it needs more; schedule_dl()
  // leaves them alone. Returns the PRBs of those that have no later chance: random access has to
  // leave these alone, too.
  GSTACK_RT const RbMask& hold_ul_places() noexcept;
  // Appends to dl_tti.pdcch, dl_tti.pdsch and tbs.
  GSTACK_RT void schedule_dl(phy::DlSlotRequest& request, DlTbs& tbs) noexcept;
  // Appends to the pdcch of the request and to the UlGrid.
  GSTACK_RT void schedule_ul(phy::UlDciRequest& request) noexcept;

  // The UE has given up its UL timing (2.10).
  GSTACK_RT bool is_out_of_sync(UeIndex ue) const noexcept;
  struct Rate {
    uint32_t dl_kbps, ul_kbps;
  };
  // With all PRBs at the present MCS, for L2Event::LinkRate
  GSTACK_RT Rate link_rate(UeIndex ue) const noexcept;

 private:
  // How long after its last UL data a UE gets grants that it has not asked for: 10 ms (2.4)
  static constexpr int32_t kProactiveSlots = 20;

  struct ChannelTokens {  // of a GBR channel
    Lcid lcid = 0;
    uint8_t place = 0;  // in UeSchedState.channels
    TokenFiller gfbr_dl, mfbr_dl, gfbr_ul, mfbr_ul;
  };
  struct Ue {
    Ue(const LinkParams& params, const UeL2Config& config) noexcept : link(params, config) {}

    size_t place = 0;  // in states_
    HarqEntity* entity = nullptr;
    DciSizes dci{};
    uint32_t tbs_lbrm_bytes = 0;
    uint8_t n_cce = 0;
    bool same_pdsch_rows = false;  // the lists of 1_0 and 1_1 have the same allocations
    bool is_bare = false;          // since release_config()
    // If it gets no DCI 0_1: the UL slots for its grants, those with its SR. The HARQ-ACK of a Msg4
    // that is repeated has the others (2.6), so the grant for an SR does not wait for its end.
    // Without an SR the later ones: that leaves the DL more slots.
    uint64_t slots_for_0_0 = 0;
    std::array<uint8_t, kMaxLcg> lcg_priority{};
    Service service = Service::Full;
    UeLink link;
    UlBuffer ul;
    TimingAdvance timing;
    bool sr_pending = false;
    bool awaits_new_tb = false;  // to end its random access
    uint16_t dl_given_up = 0;    // the process whose TB is to make room for RRC
    // Processes whose last TB L1 has received at least once, or that have had none: the UE knows
    // size and NDI. The next grant for another one may look like a repetition to it.
    uint16_t ul_heard = 0xFFFF;
    // Processes where L1 has looked for the last PUSCH, or for the last two, and found nothing
    uint16_t ul_missed = 0, ul_missed_twice = 0;
    std::array<SlotPoint, kMaxHarq> pusch_slot{};  // of the last grant for the process
    std::optional<SlotPoint> last_ul_data;
    SlotPoint last_grant{};
    TokenFiller ambr_dl, ambr_ul, integrity_ul;
    StaticVector<ChannelTokens, kMaxLc> tokens;
  };

  struct Share {  // RBs of a UE in a slot: for its urgent data, for all of it, and what it gets
    uint16_t urgent = 0, all = 0, given = 0;
  };
  struct UlCandidate {
    UeIndex ue{};
    UlOpportunity opportunity{};
    bool answers = false;    // ends a random access: at once, and only with a new TB
    bool repeats = false;    // has a TB to repeat
    bool proactive = false;  // has no data that is known
    bool fallback = false;   // DCI 0_0
    bool now = false;        // gets its grant in this slot
    bool holds = false;      // its DCI has a place before the DL assignments
    Share share;             // of new data
    RbMask held;             // PRBs of that place
  };
  struct DlPlaces {
    AckPlace ack{};
    PdcchPlace pdcch{};
  };
  struct DlFormat;
  struct UlFormat;

  Ue& at(UeIndex ue) noexcept;
  const Ue& at(UeIndex ue) const noexcept;
  UeSchedState& state_of(const Ue& ue) noexcept { return states_[ue.place]; }
  LcSchedState* channel(const Ue& ue, Lcid lcid) noexcept;
  void set_channels(Ue& ue, const UeL2Config& config) noexcept;
  void set_rates(Ue& ue, const UeL2Config& config) noexcept;
  void refill(Ue& ue, UeSchedState& state, uint32_t slots) noexcept;

  static void share_out(std::span<Share> shares, size_t n_rb) noexcept;
  // DCI 0_0 has no DAI: if the UE misses its last DL DCI, it puts fewer HARQ-ACK bits on the PUSCH
  // than L1 looks for, and L1 may read an ACK for a TB that never arrived. So a grant with 0_0 and
  // a HARQ-ACK never share a slot (2.4), and a UE that has nothing else gets separate UL slots for
  // both.
  bool has_only_0_0(const Ue& ue, UeIndex index) const noexcept {
    return states_[ue.place].fallback_only || !pucch_.has_srs(index);
  }
  static bool is_for_0_0(const Ue& ue, SlotPoint ul_slot) noexcept {
    return (ue.slots_for_0_0 >> grid_place(ul_slot) & 1U) != 0;
  }
  // From the aggregation level that the UE needs on; not on the PRBs of keep_free
  uint8_t dci_level(const Ue& ue, bool fallback) const noexcept;
  float ul_sharing() const noexcept;
  std::optional<PdcchPlace> find_dci(const Ue& ue, UeIndex index, bool fallback,
                                     const RbMask& keep_free) const noexcept;

  // They return the number of RBs, 0 if there is no room.
  uint16_t start_dl(Ue& ue, UeIndex index, const TimeAlloc& alloc, uint16_t max_rb,
                    phy::DlSlotRequest& request, DlTbs& tbs) noexcept;
  uint16_t start_ul(Ue& ue, const UlCandidate& candidate, uint16_t max_rb,
                    phy::UlDciRequest& request) noexcept;

  DlFormat dl_format(const Ue& ue) const noexcept;
  std::optional<DlPlaces> find_dl_places(const Ue& ue, UeIndex index, bool fallback) const noexcept;
  void repeat_dl(Ue& ue, UeIndex index, const TimeAlloc& longest, phy::DlSlotRequest& request,
                 DlTbs& tbs) noexcept;
  void send_dl(Ue& ue, UeIndex index, const DlFormat& format, const DlPlaces& places,
               const TimeAlloc& alloc, RbRange vrb, const RepeatShape& shape, const HarqTx& tx,
               std::optional<uint8_t> t_a, phy::DlSlotRequest& request, DlTbs& tbs) noexcept;

  UlFormat ul_format(const Ue& ue, UeIndex index, const UlOpportunity& opportunity) const noexcept;
  void plan_ul() noexcept;
  static bool may_have_more(const UeSchedState& state) noexcept;
  void add_ul_candidate(UeIndex index, bool proactive) noexcept;
  template <class Visit>
  void for_each_ul_slot(Visit visit) noexcept;
  void choose_ul(SlotPoint ul_slot) noexcept;
  uint32_t rbs_to_keep(SlotPoint ul_slot) const noexcept;
  void schedule_ul(SlotPoint ul_slot, phy::UlDciRequest& request) noexcept;
  bool repeat_ul(Ue& ue, const UlCandidate& candidate, phy::UlDciRequest& request) noexcept;
  void send_ul(Ue& ue, const UlCandidate& candidate, const UlFormat& format,
               const PdcchPlace& place, RbRange vrb, const RepeatShape& shape, const HarqTx& tx,
               uint8_t tpc, phy::UlDciRequest& request) noexcept;

  const CellLayout& layout_;
  const MacConfig& mac_;
  const TbsTable& tbs_;
  Harq& harq_;
  DlGrid& dl_grid_;
  UlGrid& ul_grid_;
  PdcchAllocator& pdcch_;
  PucchAllocator& pucch_;
  ISchedulerPolicy& policy_;
  LinkParams link_params_;
  float average_weight_;
  // Every second UL slot, by grid_place(): of the two in the TDD period the later one
  uint64_t odd_ul_slots_ = 0;

  bool started_ = false;
  float ul_sharing_ = 1;    // UEs with UL data, filtered like the average rates
  bool is_shared_ = false;  // the DL slot: more than one UE waits for a DCI
  SlotPoint slot_{};
  std::array<std::optional<Ue>, kMaxUe> ues_;
  StaticVector<UeSchedState, kMaxUe> states_;  // in any order
  StaticVector<UlCandidate, kMaxUe> ul_;       // of this slot, in the order of service
  RbMask held_for_last_;                       // of held_, that of grants with no later chance
  RbMask held_;                                // for the DCIs of those that hold a place
};

}  // namespace gstack::ran
