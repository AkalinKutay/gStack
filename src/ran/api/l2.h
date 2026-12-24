#pragma once

#include <cstdint>
#include <type_traits>

#include "common/buffer/buffer_ptr.h"
#include "common/time/slot_point.h"
#include "phy/api/messages.h"
#include "ran/api/types.h"

// Commands from ran-cp to ran-slot and events back (ran-protocols.md 10.3). ran-slot applies the
// commands in the order of the ring. Whoever takes a message off the ring takes over the BufferRef
// in it, whatever becomes of the message.
namespace gstack::ran {

struct L2Command {
  enum class Type : uint8_t {
    // The cell; ue = kNoUe
    StartCell,     // Start of L1; ran-cp waits for NG Setup and the radio. Answer: CellState
    StopCell,      // Stop of L1; HARQ state is lost, so every UE counts as RadioLinkFailure (2.12)
    SetAdmission,  // random access. Closed until the first one; Stop and Start change nothing
    SetMib,
    SetSystemInfo,
    Page,  // sends the PCCH message in the paging occasion of that frame
    // A UE
    CcchResponse,  // Msg4 with the contention resolution identity; ue = kNoUe in an RRCReject
    // Binds the TC-RNTI to the UE, opens SRB1 with its DL and makes the configuration the active
    // one; starts in transition mode (2.4). Written before the CcchResponse of the RRCSetup.
    AddUe,
    // Prepares a configuration and starts transition mode. New LCIDs open with their epoch and
    // their DL closed; the DL of LCIDs it lacks closes, but they live until RemoveBearers. The
    // PUCCH, SR, CSI and SRS resources of both configurations are served. Written before the RRC
    // message.
    ReconfigureUe,
    // The Complete has come: the prepared configuration is the active one, transition mode ends.
    // Follows ReconfigureUe at once if no RRC message is needed (GFBR, MFBR or AMBR only).
    ActivateConfig,
    // Drops HARQ (HarqRelease), RLC and counters. A TC-RNTI goes back to the FIFO of ran-slot, the
    // C-RNTI of a key refresh does not (types.h).
    RemoveUe,
    // Bearers (9.5)
    QuiesceBearers,
    ResumeBearers,  // opens the DL of lcid_mask
    RemoveBearers
  } type;
  struct Admission {
    // false only while there is no AMF: connected UEs need random access too. To take no new UE,
    // RRC answers RRCSetupRequest with RRCReject.
    bool ra_enabled;
    uint8_t backoff_index;  // BI in the RAR, 0-13; 0xFF: no BI
  };
  struct SystemInfo {                      // encoded BCCH-DL-SCH message
    uint8_t index;                         // 0: SIB1; from 1: SI message
    uint16_t period_frames, window_slots;  // of an SI message; not read for SIB1
    bool at_next_period;  // true: Short Message now, the content at the next change (6.1)
    BufferRef sdu;
  };
  struct PagingMessage {
    uint16_t sfn;    // paging frame; ran-cp has merged the records (2.5)
    BufferRef pcch;  // encoded PCCH message
  };
  struct CcchMessage {  // RRCSetup | RRCReject
    Rnti tc_rnti;
    bool release_rnti;  // RRCReject: the TC-RNTI is free after the ACK
    BufferRef sdu;
  };
  struct UeConfigRef {
    uint16_t config;  // index in the UeConfigPool
    Rnti c_rnti;      // AddUe only
  };
  struct Bearers {
    uint64_t lcid_mask;  // bit = LCID
    // QuiesceBearers: those whose DL stays open. Not read with on_arrival: there the whole DL opens
    // with the first tb_ok PUSCH on the new C-RNTI (9.5, step 5).
    uint64_t resume_mask;
    uint16_t epoch;
    Rnti rnti;        // QuiesceBearers: new C-RNTI of the UE
    bool on_arrival;  // QuiesceBearers, true: when Msg3 with the new C-RNTI comes
  };

  uint32_t seq;  // ran-cp counts over l2_cmd and up_cmd together; for log and trace only
  UeKey ue;
  union {
    Admission admission;
    uint32_t mib;  // SetMib: 24 bits, the SFN field is 0
    SystemInfo system_info;
    PagingMessage page;
    CcchMessage ccch;
    UeConfigRef ue_config;  // AddUe, ReconfigureUe
    Bearers bearers;
  };
};

struct L2Event {
  enum class Type : uint8_t {
    CellState,
    UlCcch,
    ContentionResolved,
    // The UE gets no data any more. Bearers, configurations and epochs stay, and RLC still takes
    // SDUs. Not reported again before RadioLinkRecovered or the re-establishment (2.12).
    //   Dtx, TimingAlignment: the UE may come back. An SR gets a grant and a Msg3 with the C-RNTI
    //     MAC CE its usual answer (2.6). Dtx: HARQ processes and NDIs stay. TimingAlignment: the UL
    //     processes were released when the timer expired (2.10) and only their last NDIs are kept;
    //     each starts again with a new TB and a toggled NDI. The DL TBs without ACK stay and are
    //     repeated with the same NDI.
    //   RlcMaxRetx: only a re-establishment helps. HARQ is released, and neither an SR nor a Msg3
    //     with the C-RNTI MAC CE is answered. Every UE is in this state after StopCell, without the
    //     event.
    // RemoveUe ends it, too.
    RadioLinkFailure,
    // After Dtx or TimingAlignment: a tb_ok Msg3 with the C-RNTI MAC CE came, or a tb_ok PUSCH on
    // the grant for an SR. After a Msg3 UlResourcesLost follows.
    RadioLinkRecovered,
    TimingAlignmentLost,
    UlResourcesLost,
    SrbDelivered,
    // ran-slot does not read this UeConfigPool entry any more. ActivateConfig returns the one that
    // was active, ReconfigureUe a prepared one that it replaces, RemoveUe all of the UE. Handled
    // also if the generation is old, because it comes after RemoveUe.
    ConfigReleased,
    GbrNotFulfilled,
    GbrFulfilled,
    LinkRate
  } type;
  enum class RlfCause : uint8_t { RlcMaxRetx, Dtx, TimingAlignment };
  struct Cell {  // the ControlResponse to Start or Stop
    bool running;
    phy::ErrorCode error;
  };
  struct UlCcchMessage {
    Rnti tc_rnti;
    BufferRef sdu;
  };
  struct LinkFailure {
    RlfCause cause;
    Lcid lcid;  // RlcMaxRetx only
    // Of SRB1 when ran-slot wrote the event. ran-cp drops an older one than its own: a
    // re-establishment has ended that failure (ran-protocols.md 6.6).
    uint16_t epoch;
  };
  struct SrbDelivery {  // unbroken RLC acknowledgement of an SRB
    Lcid lcid;
    uint16_t epoch;  // the SN starts again in every epoch
    uint32_t pdcp_sn_up_to;
  };
  struct Rate {  // with all PRBs at the present MCS; once a second for every UE
    uint32_t dl_kbps, ul_kbps;
  };

  uint32_t seq;
  UeKey ue;
  SlotPoint slot;
  union {
    Cell cell;
    UlCcchMessage ul_ccch;  // ue = kNoUe
    Rnti rnti;              // ContentionResolved
    LinkFailure rlf;
    SrbDelivery srb_delivered;
    uint16_t config;  // ConfigReleased: index in the UeConfigPool
    Lcid lcid;        // GbrNotFulfilled, GbrFulfilled
    Rate link_rate;
  };
};

static_assert(std::is_trivially_copyable_v<L2Command> && std::is_trivially_copyable_v<L2Event>);

}  // namespace gstack::ran
