#pragma once

#include <array>
#include <cstdint>
#include <optional>

#include "common/buffer/buffer_ptr.h"
#include "common/rt/rt_path.h"
#include "common/time/slot_point.h"
#include "phy/api/messages.h"
#include "ran/api/types.h"
#include "ran/api/ue_config.h"
#include "ran/mac/harq/harq_release.h"

// HARQ processes of one UE or of one random access (ran-protocols.md 2.3). The scheduler starts and
// repeats transmissions; what L1 reports comes in through Harq (harq.h).
namespace gstack::ran {

inline constexpr uint8_t kDefaultDlProcesses = 8;  // TS 38.214 V17.16.0 5.1, before RRC gives more
inline constexpr uint8_t kMaxNotProcessed = 4;     // in a row for one TB: an internal error
// NACKs until a DL TB is given up although the UE may not have received any DCI for it, see
// on_ack(). Every one of 8 is missed with probability 1e-16 at 1 % loss and 2.6e-6 at 20 %.
inline constexpr uint8_t kMaxUnprovenTx = 8;

struct HarqOwner {
  enum class Kind : uint8_t { Ue, RandomAccess } kind;
  uint16_t index;  // UeIndex | 0 ... kMaxRaHarq - 1
  friend constexpr bool operator==(const HarqOwner&, const HarqOwner&) = default;
};

// The TB as its first DCI gave it. A repetition may use other RBs and another MCS, but not another
// size. With an MCS that has no code rate (above max_mcs()) the UE takes the size from an earlier
// DCI, and no result proves that it has got one: a missed DCI can read as NACK, too.
struct HarqTb {
  uint32_t size_bytes;
  uint8_t ldpc_base_graph, n_cb;
  McsTable mcs_table;
  uint8_t mcs;
  uint16_t n_rb;
  uint8_t n_data_symbols;
};

struct HarqTx {  // for the DCI and the PDU of one transmission
  uint8_t harq_id;
  bool ndi;
  uint8_t rv;
  bool new_data;  // PdschPdu.new_data, PuschPdu.new_data
};

// What a result says about the link; the tables of 2.3
enum class Olla : uint8_t { None, Ack, Nack };
enum class Contact : uint8_t { None, Heard, Missed };  // counter of 2.12: keep, clear, add 1
struct LinkEffect {
  Olla olla;
  Contact contact;
  bool raise_al;  // the PDCCH was probably missed: one aggregation level more
};

class HarqEntity {
 public:
  HarqEntity(HarqOwner owner, HarqReleaseQueue& releases) noexcept
      : owner_(owner), releases_(&releases) {}
  HarqEntity(const HarqEntity&) = delete;
  HarqEntity& operator=(const HarqEntity&) = delete;

  HarqOwner owner() const noexcept { return owner_; }
  Rnti rnti() const noexcept { return rnti_; }

  // --- Life. Each of these makes all results on the way stale. ---------------------------------

  // A UE starts with kDefaultDlProcesses; set_processes() gives the rest at ActivateConfig.
  GSTACK_RT void open(Rnti rnti, uint8_t n_dl, uint8_t n_ul, uint8_t max_tx) noexcept;
  // RlcMaxRetx, StopCell: HarqRelease in L1. Only a MAC reset may follow: the NDIs stay, and the UE
  // may not have the last one of a DL TB that is gone.
  GSTACK_RT void release_all() noexcept;
  // timeAlignmentTimer (2.10): the UE empties its buffers and keeps its NDIs. UL: every grant is a
  // new TB for it then, so all processes are released, in L1 too. Its timer may expire later than
  // this one, if the answer to the last TA command was lost; until then the buffers are full and a
  // process whose last NDI is not known is in doubt, see release_ul(). DL: it still tells a new TB
  // by the NDI alone (TS 38.321 V17.15.0 5.3.2.2), so every TB without an ACK goes to dl_repeat()
  // at once, with the same NDI and RV 0; its block stays. Free processes stay free.
  GSTACK_RT void release_ul_and_repeat_dl() noexcept;
  // MAC reset, also with a new C-RNTI: HarqRelease for the old one, NDIs 0.
  GSTACK_RT void reset(Rnti rnti) noexcept;
  // The UE or the random access is gone: HarqRelease. No RNTI afterwards.
  GSTACK_RT void close() noexcept;
  // A random access whose TC-RNTI is now the C-RNTI of a UE: without HarqRelease, which would hit
  // the processes of the UE.
  GSTACK_RT void close_bound() noexcept;

  // Fewer than now only while all are free, for example after reset().
  GSTACK_RT void set_processes(uint8_t n_dl, uint8_t n_ul) noexcept;

  // --- DL --------------------------------------------------------------------------------------

  // Sets of processes, bit = harq_id: free, and waiting for a repetition
  GSTACK_RT uint16_t dl_free() const noexcept { return dl_sets_.free & dl_sets_.usable; }
  GSTACK_RT uint16_t dl_repeat() const noexcept { return dl_sets_.repeat; }
  // The one of dl_repeat() that was sent first
  GSTACK_RT std::optional<uint8_t> oldest_dl_repeat() const noexcept;
  // slot: of the DCI and the PDSCH. Then PucchAllocator::add_ack().
  GSTACK_RT HarqTx start_dl(uint8_t harq_id, SlotPoint slot, const HarqTb& tb) noexcept;
  GSTACK_RT HarqTx repeat_dl(uint8_t harq_id, SlotPoint slot) noexcept;
  // The MAC PDU of the TB; kept for repetitions.
  GSTACK_RT void set_dl_block(uint8_t harq_id, BufferPtr block) noexcept;
  GSTACK_RT BufferRef share_dl_block(uint8_t harq_id) const noexcept;  // for TxTb
  GSTACK_RT const HarqTb& dl_tb(uint8_t harq_id) const noexcept { return dl_[harq_id].tb; }

  // --- UL --------------------------------------------------------------------------------------

  GSTACK_RT uint16_t ul_free() const noexcept { return ul_sets_.free & ul_sets_.usable; }
  GSTACK_RT uint16_t ul_repeat() const noexcept { return ul_sets_.repeat; }
  GSTACK_RT std::optional<uint8_t> oldest_ul_repeat() const noexcept;
  // granted_in: DL slot of the DCI or RAR; ul_slot: see next_ul_slot(). Then UlGrid::add_pusch().
  GSTACK_RT HarqTx start_ul(uint8_t harq_id, SlotPoint granted_in, SlotPoint ul_slot,
                            const HarqTb& tb) noexcept;
  GSTACK_RT HarqTx repeat_ul(uint8_t harq_id, SlotPoint granted_in, SlotPoint ul_slot) noexcept;
  GSTACK_RT const HarqTb& ul_tb(uint8_t harq_id) const noexcept { return ul_[harq_id].tb; }

  // Gives up one process, whatever it does: HarqRelease for it in L1, a result on the way becomes
  // stale, and a PUSCH that is granted but not yet requested from L1 is left out. The NDI stays, so
  // the next grant is a new TB with a toggled one. For process 0 after a Msg3 with the C-RNTI MAC
  // CE: Msg3 took its HARQ buffer in the UE (TS 38.321 V17.15.0 5.4.2.1), and a repetition of the
  // old TB would bring that Msg3 again.
  // If the old TB was never heard, the UE may have missed its DCI, and then the toggled NDI is not
  // new to it: it would send Msg3 for ever. So the TBs that follow get one transmission each until
  // one is heard; the NDI toggles with every one of them.
  GSTACK_RT void release_ul(uint8_t harq_id) noexcept;
  // The scheduler gives up a TB of which L1 has never heard anything, so the UE has probably missed
  // its DCI. To this UE a toggled NDI would be that of the TB before: it would send that again,
  // although it was delivered long ago. So the next TBs have the NDI of this one until one is
  // heard. A UE that has the TB after all sends it then, for the first time that anybody hears it.
  GSTACK_RT void release_unheard_ul(uint8_t harq_id) noexcept;

  // Order of the grants (2.2); nullopt: there was none since open() or reset().
  std::optional<SlotPoint> last_ul_slot() const noexcept { return last_ul_slot_; }
  std::optional<SlotPoint> last_grant_slot() const noexcept { return last_grant_slot_; }
  // The last UL slot granted, if it is still to come at dl_slot: the next grant must be for a later
  // one. A comparison with a slot of hours ago would turn round when the slot numbers wrap.
  GSTACK_RT std::optional<SlotPoint> ul_slot_ahead(SlotPoint dl_slot) const noexcept;
  // Whether the result of a PUSCH in this slot is still to come
  GSTACK_RT bool awaits_pusch(SlotPoint ul_slot) const noexcept;

  // --- For Harq, UlGrid and PucchAllocator -----------------------------------------------------

  // A result or a plan is valid while life and sequence number are those it was made with (2.3).
  // They go on counting when the object gets a new owner.
  uint32_t life() const noexcept { return life_; }
  GSTACK_RT uint32_t dl_seq(uint8_t harq_id) const noexcept { return dl_[harq_id].seq; }
  GSTACK_RT uint32_t ul_seq(uint8_t harq_id) const noexcept { return ul_[harq_id].seq; }

  struct Step {  // what a result did to its process
    Olla olla;
    bool given_up;       // the TB is lost for HARQ
    bool not_processed;  // because of kMaxNotProcessed
  };
  enum class AckState : uint8_t { Ack, Nack, Dtx, NotProcessed };
  // proves_dci: a NACK here is an answer to the DCI and not the filling for one that was missed. A
  // TB is given up after max_tx NACKs only with such a proof: if the UE did not have its NDI, it
  // would take the next TB of the process for a repetition of the one before, acknowledge it and
  // drop it. Without one, which a UE that always has a PUSCH never gives, after kMaxUnprovenTx.
  GSTACK_RT Step on_ack(uint8_t harq_id, AckState state, bool proves_dci) noexcept;
  // Whether the UE is sure to have received a DCI of the TB in the process, so that it knows the
  // NDI and the TB size (for a repetition with a reserved MCS, TS 38.214 V17.16.0 5.1.3.2).
  GSTACK_RT bool is_dl_dci_proven(uint8_t harq_id) const noexcept { return dl_[harq_id].ndi_known; }
  struct PuschState {
    phy::DetState detected;
    bool tb_ok;
    bool cut_short;  // deadline_hit or PoolExhausted: says nothing about the link
  };
  GSTACK_RT Step on_pusch(uint8_t harq_id, const PuschState& state) noexcept;
  // The DL slot was not on the air (LateRequest, SlotMissed).
  GSTACK_RT void on_dl_lost(SlotPoint slot) noexcept;
  // Whether that happened to the slot with the grant of the PUSCH that is on the way
  GSTACK_RT bool grant_lost(uint8_t harq_id) const noexcept { return ul_[harq_id].grant_lost; }

 private:
  // Bit = harq_id. A process that is neither free nor to be repeated waits for its result. The
  // scheduler asks for these sets in every slot and for every UE.
  struct Sets {
    uint16_t usable = 0, free = 0xFFFF, repeat = 0;

    uint16_t waiting() const noexcept { return static_cast<uint16_t>(~(free | repeat)); }
    void to_free(uint8_t id) noexcept { move(id, true, false); }
    void to_waiting(uint8_t id) noexcept { move(id, false, false); }
    void to_repeat(uint8_t id) noexcept { move(id, false, true); }

   private:
    void move(uint8_t id, bool is_free, bool is_repeat) noexcept {
      const auto rest = static_cast<uint16_t>(~(1U << id));
      free = static_cast<uint16_t>((free & rest) | (is_free ? 1U << id : 0U));
      repeat = static_cast<uint16_t>((repeat & rest) | (is_repeat ? 1U << id : 0U));
    }
  };
  struct Process {
    bool ndi = false;
    uint8_t rv_index = 0;       // in 0, 2, 3, 1
    uint8_t n_tx = 0;           // those that count for max_tx
    uint8_t not_processed = 0;  // in a row
    // DL: a transmission may have reached the UE. UL: L1 has received one.
    bool had_result = false;
    bool grant_lost = false;  // UL
    // Whether the UE is sure to have the last NDI: it has sent a PUSCH or a HARQ-ACK for it
    bool ndi_known = true;
    bool ndi_in_doubt = false;  // UL: it may take the next one for a repetition of something else
    bool keeps_ndi = false;     // UL: see release_unheard_ul()
    uint32_t seq = 0;
    SlotPoint slot{};  // DL: PDSCH, UL: PUSCH
    SlotPoint granted_in{};
    HarqTb tb{};
  };
  struct DlProcess : Process {
    BufferPtr block;
  };

  void drop_all() noexcept;
  void start_over() noexcept;
  void free_dl(uint8_t harq_id) noexcept;
  void free_ul(uint8_t harq_id) noexcept;
  void note_grant(SlotPoint granted_in, SlotPoint ul_slot) noexcept;

  HarqOwner owner_;
  HarqReleaseQueue* releases_;
  Rnti rnti_ = 0;
  uint8_t max_tx_ = 0;
  Sets dl_sets_, ul_sets_;
  uint32_t life_ = 0;
  std::optional<SlotPoint> last_ul_slot_, last_grant_slot_;
  std::array<DlProcess, kMaxHarq> dl_;
  std::array<Process, kMaxHarq> ul_;
};

}  // namespace gstack::ran
