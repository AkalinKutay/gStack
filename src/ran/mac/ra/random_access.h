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
#include "ran/api/ue_config.h"
#include "ran/mac/harq/harq.h"
#include "ran/mac/pdu/dl_pdu.h"
#include "ran/mac/pdu/ul_pdu.h"
#include "ran/mac/ra/tc_rnti_fifo.h"
#include "ran/mac/ra/ue_links.h"
#include "ran/mac/sched/broadcast/common_pdsch.h"
#include "ran/mac/sched/grid/ul_grid.h"
#include "ran/mac/sched/pucch/pucch_allocator.h"

// Random access of the cell from Msg1 to the end of the contention resolution, and with it the
// C-RNTIs of the UEs and the way back of a UE that was lost (ran-protocols.md 2.6, 2.10, 2.12,
// 9.5). Contention-based with 4 steps, TS 38.321 V17.15.0 5.1; there is no other kind in the cell.
namespace gstack::ran {

// SRB1 of a UE that re-establishes: its first PDU goes with the contention resolution identity.
// Implemented by mac/slot.
class IMsg4Source {
 public:
  virtual ~IMsg4Source() = default;
  // With MAC subheaders; 0: RRC has not answered yet.
  GSTACK_RT virtual size_t srb1_bytes(UeIndex, SlotPoint) const noexcept = 0;
  GSTACK_RT virtual void write_srb1(UeIndex, SlotPoint, DlPduWriter&) noexcept = 0;
};

struct Msg3 {  // what a decoded Msg3 is, and what the caller has to do, in this order
  enum class Kind : uint8_t {
    Useless,  // nothing that anybody waits for
    Ccch,     // L2Event::UlCcch with tc_rnti and the SDU
    CRnti     // a UE is back
  } kind;
  Rnti tc_rnti;
  UlSubPdu ccch;
  // CRnti
  UeIndex ue;
  bool recovered;  // RadioLinkRecovered, also before a change over (2.6)
  // The C-RNTI of its key refresh: HARQ is reset, now the bearers change over, before any SDU of
  // this PDU is handled (9.5, step 4). Neither of the two events below then.
  bool refreshed;
  bool contention_resolved;  // L2Event::ContentionResolved: all ACKs of its Msg4 were lost
  bool resources_lost;       // UlResourcesLost, SR and CSI off, fallback DCI only
  // true: the scheduler gives the UE a grant for a new transmission on its C-RNTI at once, which
  // ends the random access (TS 38.321 V17.15.0 5.1.5). Unless refreshed, UL process 0 has been
  // released: what was granted for it is void. The grant takes another process if one is free,
  // because only of process 0 the NDI that the UE has may be unknown (2.6). false: nothing at all
  // may be sent to the UE, and the rest of the PDU is void.
  bool answered;
  // The timing advance of the RAR; the UE has taken it over only if its timeAlignmentTimer was not
  // running (TS 38.321 V17.15.0 5.2).
  uint16_t t_a;
};

struct RandomAccessCounters {
  uint64_t preambles = 0;
  uint64_t preambles_dropped = 0;  // closed, more than 64 at once, or no room in the RAR window
  uint64_t rars = 0;               // responses, not PDUs
  uint64_t msg3_lost = 0;          // given up without a tb_ok
  uint64_t msg3_useless = 0;       // Msg3::Kind::Useless
  uint64_t late_answers = 0;       // CcchResponse after the end of the contention resolution
  uint64_t msg4_lost = 0;          // not acknowledged in time
  uint64_t orders = 0;
};

class RandomAccess {
 public:
  RandomAccess(const CellLayout& layout, const TbsTable& tbs, CommonPdsch& pdsch,
               PdcchAllocator& pdcch, UlGrid& ul_grid, PucchAllocator& pucch, Harq& harq) noexcept;
  RandomAccess(const RandomAccess&) = delete;
  RandomAccess& operator=(const RandomAccess&) = delete;

  // --- Commands ----------------------------------------------------------------------------------

  GSTACK_RT void set_admission(const L2Command::Admission& admission) noexcept;
  // Opens the HARQ entity of the UE with the TC-RNTI. Its Msg4 follows with answer_ccch().
  GSTACK_RT void add_ue(UeIndex ue, Rnti c_rnti, const HarqConfig& harq) noexcept;
  // Takes over the right to the SDU. RRCSetup after add_ue(), RRCReject without a UE. Before a Msg4
  // with an RRCSetup is repeated, PucchAllocator::set_ue() must have been called for the UE: the
  // place of the ACK then also depends on the PUCCH-Config of that RRCSetup (2.6).
  GSTACK_RT void answer_ccch(const L2Command::CcchMessage& message) noexcept;
  // QuiesceBearers with on_arrival
  GSTACK_RT void await_refresh(UeIndex ue, Rnti rnti) noexcept { links_.await_refresh(ue, rnti); }
  // QuiesceBearers without on_arrival, for the re-establishment: resets HARQ, also in L1, and
  // moves the UE to the TC-RNTI of its Msg3. Its Msg4 follows when srb1_bytes() has something.
  GSTACK_RT void reestablish_ue(UeIndex ue, Rnti tc_rnti) noexcept { change_rnti(ue, tc_rnti); }
  // Closes the HARQ entity of the UE.
  GSTACK_RT void remove_ue(UeIndex ue) noexcept;
  // After Harq::on_stopped()
  GSTACK_RT void on_stopped() noexcept;

  // --- State of the UEs --------------------------------------------------------------------------

  const UeLinks& links() const noexcept { return links_; }
  // Msg4 of the UE is not acknowledged yet. DL process 0 is not the scheduler's then, and nothing
  // else goes to the UE but a grant that answers an SR, which shows that it has got Msg4.
  GSTACK_RT bool awaits_msg4_ack(UeIndex ue) const noexcept;
  // Dtx or RlcMaxRetx. true: RadioLinkFailure is to be reported. Never while a key refresh is
  // awaited (9.5). RlcMaxRetx releases the HARQ processes.
  GSTACK_RT bool fail_link(UeIndex ue, L2Event::RlfCause cause) noexcept;
  // The timeAlignmentTimer has expired: releases the UL HARQ processes and starts the PDCCH orders.
  // The DL TBs without ACK stay and are repeated when the UE is back: a new TB could look to it
  // like a repetition of the one before (2.10, 2.12).
  GSTACK_RT void lose_timing(UeIndex ue) noexcept;

  // --- Results of L1 -----------------------------------------------------------------------------

  // slot: PhyIndication.slot
  GSTACK_RT void on_rach(const phy::RachEntry& rach, SlotPoint slot) noexcept;
  // Every result; those that do not concern a random access are passed over.
  GSTACK_RT void on_crc(const CrcResult& result) noexcept;
  // The UE whose contention is resolved now: L2Event::ContentionResolved
  GSTACK_RT std::optional<UeIndex> on_uci(const UciResult& result) noexcept;
  // TB of a PUSCH whose entity belongs to a random access
  GSTACK_RT Msg3 on_msg3(const RxDataResult& result, std::span<const uint8_t> tb) noexcept;
  struct Heard {
    bool recovered;            // RadioLinkRecovered
    bool contention_resolved;  // L2Event::ContentionResolved: the ACK of Msg4 was lost
  };
  // tb_ok PUSCH of a UE
  GSTACK_RT Heard on_pusch(UeIndex ue) noexcept;

  // --- The tick ----------------------------------------------------------------------------------

  // After results and commands, before anything is scheduled. Set mask of the UEs with a
  // RadioLinkFailure by TimingAlignment.
  GSTACK_RT uint32_t advance(SlotPoint slot) noexcept;
  // RAR, Msg4 and PDCCH orders: steps 4 and 5 of the DL order in 2.4. listening: set mask of the
  // UEs that monitor the PDCCH in the slot (2.11). keep_free: PRBs that the scheduler holds for the
  // DCIs of UL grants that no later slot can give. A DCI of random access goes down to level 4 to
  // miss them, or waits for another slot; otherwise the UEs would lose the UL slot for it.
  GSTACK_RT void schedule_dl(SlotPoint slot, IMsg4Source& source, uint32_t listening,
                             const RbMask& keep_free, phy::DlSlotRequest& request) noexcept;
  // First step of the UL order; the same for keep_free
  GSTACK_RT void schedule_msg3_repetition(SlotPoint slot, const RbMask& keep_free,
                                          phy::DlSlotRequest& request) noexcept;
  // After PucchAllocator::build()
  GSTACK_RT void add_prach(SlotPoint slot, phy::UlTtiRequest& request) const noexcept;

  const RandomAccessCounters& counters() const noexcept { return counters_; }
  // Accesses that hold a HARQ entity or a TC-RNTI, and RNTIs in use
  size_t n_open() const noexcept;
  size_t n_rntis() const noexcept { return rntis_.n_used(); }

 private:
  static constexpr size_t kMaxPreambles = 64;

  struct Preamble {  // waits for its RAR
    SlotPoint slot;
    SlotPoint window_end;  // first slot after the ra-ResponseWindow
    phy::RachEntry rach;
  };
  struct Access {  // from the RAR on; harq.ra() of the same index has Msg3
    enum class Step : uint8_t { Free, Msg3, Decoded, Ccch, Msg4 } step = Step::Free;
    Rnti tc_rnti = 0;
    uint16_t t_a = 0;
    uint8_t n_msg3 = 0;    // transmissions, whatever became of them
    bool heard = false;    // Msg3, decoded or not
    SlotPoint deadline{};  // first slot after the ra-ContentionResolutionTimer of the UE
    std::array<uint8_t, 6> identity{};  // of the contention resolution: the CCCH SDU
    // Msg4: with the RRC message, or for a re-establishment without
    BufferPtr ccch;
    std::optional<UeIndex> ue;  // whose HARQ entity has Msg4; nullopt: an RRCReject
    bool msg4_sent = false;
    std::optional<SlotPoint> setup_sent;  // the first Msg4 if it brings an RRCSetup
  };

  struct Msg3Place {
    SlotPoint slot;
    uint8_t time_alloc;
    RbRange rb;
  };

  HarqEntity& dl_entity(const Access& access) noexcept;
  Access* access_of(Rnti tc_rnti) noexcept;
  Access* access_of(UeIndex ue) noexcept;
  // Without the UE that it was bound to: HARQ is closed and the RNTI put back.
  void close(Access& access) noexcept;
  // The UE is there. true: it has got the Msg4 that waits for its ACK.
  bool end_msg4(UeIndex ue) noexcept;
  void drop_ended(Access& access, SlotPoint slot) noexcept;
  void bind(UeIndex ue, Rnti rnti, Access::Step step) noexcept;
  void change_rnti(UeIndex ue, Rnti rnti) noexcept;
  std::optional<UeIndex> find_ue(Rnti c_rnti) const noexcept;
  bool awaits_msg3() const noexcept;

  std::optional<PdcchPlace> find_dci(SlotPoint slot, const RbMask& keep_free) const noexcept;
  void schedule_rar(SlotPoint slot, const RbMask& keep_free, phy::DlSlotRequest& request) noexcept;
  std::optional<RbRange> find_msg3_rbs(SlotPoint ul_slot, const HarqEntity& entity,
                                       SlotPoint dl_slot) const noexcept;
  std::optional<Msg3Place> find_msg3_place(SlotPoint rar_slot,
                                           const HarqEntity& entity) const noexcept;
  std::optional<RandomAccessResponse> open(const Preamble& preamble, SlotPoint rar_slot) noexcept;
  bool send_msg4(Access& access, SlotPoint slot, IMsg4Source& source, const RbMask& keep_free,
                 phy::DlSlotRequest& request) noexcept;
  void schedule_order(SlotPoint slot, uint32_t listening, const RbMask& keep_free,
                      phy::DlSlotRequest& request) noexcept;
  void add_msg3(HarqEntity& entity, const HarqTx& tx, SlotPoint granted_in, SlotPoint ul_slot,
                RbRange rb) noexcept;

  const CellLayout& layout_;
  CommonPdsch& pdsch_;
  PdcchAllocator& pdcch_;
  UlGrid& ul_grid_;
  PucchAllocator& pucch_;
  Harq& harq_;
  HarqTb msg3_tb_;
  FreqField rar_freq_;
  int32_t contention_slots_;

  RandomAccessCounters counters_;
  bool enabled_ = false;  // until the first SetAdmission
  std::optional<uint8_t> backoff_index_;
  TcRntiFifo rntis_;
  UeLinks links_;
  StaticVector<Preamble, kMaxPreambles> preambles_;  // in the order of arrival
  std::optional<SlotPoint> backoff_sent_;            // PRACH slot whose UEs have a backoff
  std::array<Access, kMaxRaHarq> accesses_;
};

}  // namespace gstack::ran
