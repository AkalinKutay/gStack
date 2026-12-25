#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>

#include "common/buffer/buffer_ptr.h"
#include "common/rt/rt_path.h"
#include "common/time/slot_point.h"
#include "common/types.h"
#include "phy/api/messages.h"
#include "ran/api/l2.h"
#include "ran/api/ngap.h"
#include "ran/api/types.h"
#include "ran/api/ue_config.h"
#include "ran/api/up.h"

// Interfaces between the modules of one thread (ran-protocols.md 10.4). Modules of src/ran see each
// other only through src/ran/api.
//
// Buffer rights: a method that gets a message with a BufferRef, or a BufferPtr, takes over the
// right. If it returns false it took nothing, and the right is still the caller's. A BufferView is
// lent for the call; whoever needs the bytes for longer copies the view.
namespace gstack::ran {

// === ran-slot =================================================================================

class IRlcSink {  // where RLC delivers; implemented by mac/slot
 public:
  virtual ~IRlcSink() = default;
  // ul_sdu | ul_srb. false: the ring is full. AM: the PDU that completed the SDU counts as not
  // received, so no STATUS PDU acknowledges it and the peer sends it again. UM: the SDU is dropped.
  GSTACK_RT virtual bool on_sdu(const RlcRxSdu&) noexcept = 0;
  // rlc_status; for an SRB L2Event::SrbDelivered. false: full, RLC reports again in a later tick.
  GSTACK_RT virtual bool on_status(const RlcStatus&) noexcept = 0;
  GSTACK_RT virtual void on_max_retx(const BearerId&) noexcept = 0;
};

class IRlcEntity {  // UM or AM
 public:
  virtual ~IRlcEntity() = default;
  // STATUS PDU, retransmissions and new data
  GSTACK_RT virtual uint32_t pending_bytes(SlotPoint) const noexcept = 0;
  // Arrival of the oldest SDU that was not sent completely (2.4.1, class B); nullopt: there is none
  GSTACK_RT virtual std::optional<uint32_t> head_arrival_us() const noexcept = 0;
  // One RLC PDU. Returns its size; 0: nothing to send, or out is too small.
  GSTACK_RT virtual size_t pull_pdu(std::span<uint8_t> out, SlotPoint) noexcept = 0;
  GSTACK_RT virtual void on_pdu(const BufferView& pdu, SlotPoint) noexcept = 0;
  GSTACK_RT virtual void push_sdu(const RlcSdu&) noexcept = 0;
  GSTACK_RT virtual void tick(SlotPoint) noexcept = 0;
  // UM: drops SDUs older than discard_ms of which nothing was sent (3.4), reports them as Delivered
  // and returns their number, which counts for the PER (2.4.1). now_us is on the axis of
  // RlcSdu.arrival_us. AM: 0.
  GSTACK_RT virtual uint32_t discard_expired(uint32_t now_us) noexcept = 0;
  // mode and sn_bits stay as they are.
  GSTACK_RT virtual void reconfigure(const RlcConfig&) noexcept = 0;
  // Lets go of every SDU and starts anew in the epoch; the buffer rights follow in the next slots
  // (9.5).
  GSTACK_RT virtual void reestablish(uint16_t epoch) noexcept = 0;
};

class IRlcFactory {  // the entities are allocated at start-up: max_ue * kMaxLc
 public:
  virtual ~IRlcFactory() = default;
  // nullptr: none is left.
  GSTACK_RT virtual IRlcEntity* open(const BearerId&, const RlcConfig&, IRlcSink&) noexcept = 0;
  GSTACK_RT virtual void close(IRlcEntity*) noexcept = 0;
};

// NOLINTBEGIN(cppcoreguidelines-pro-type-member-init): whoever makes one fills in all of it.
struct LcSchedState {  // DL, one for each LCID
  Lcid lcid;
  const LogicalChannelConfig* config;
  bool dl_open;  // closed by QuiesceBearers, opened by ResumeBearers (9.5)
  uint32_t pending_bytes, head_wait_us;
  // Bytes (2.4.1)
  int64_t gfbr_dl_tokens, mfbr_dl_tokens, gfbr_ul_tokens, mfbr_ul_tokens;
};
struct UeSchedState {  // what a policy sees; owned by mac/sched
  UeKey ue;
  Rnti rnti;
  const UeL2Config* config;
  bool fallback_only;  // fallback DCI only (2.4)
  StaticVector<LcSchedState, kMaxLc> channels;
  std::array<uint32_t, kMaxLcg> ul_bsr_bytes;
  std::array<uint32_t, kMaxLcg> ul_wait_us;
  bool sr_pending;
  uint32_t ul_granted_bytes;  // grants on the air
  uint8_t dl_free_harq, ul_free_harq;
  uint8_t dl_mcs, ul_mcs;  // after OLLA
  int8_t phr_db;
  uint16_t phr_n_rb;                                            // of the PUSCH that reported phr_db
  float dl_avg_bps, ul_avg_bps;                                 // the average rate of 2.4
  int64_t ambr_dl_tokens, ambr_ul_tokens, integrity_ul_tokens;  // bytes
  SlotPoint active_from, active_until;  // DRX active time, without active_until; from mac/sched/drx

  // Whether the UE listens to the PDCCH in the slot; always without DRX (2.11).
  GSTACK_RT bool is_active(SlotPoint slot) const noexcept {
    return !config->sched.drx.enabled ||
           (slot_distance(slot, active_from) >= 0 && slot_distance(active_until, slot) > 0);
  }
};
// NOLINTEND(cppcoreguidelines-pro-type-member-init)

class ISchedulerPolicy {
 public:
  virtual ~ISchedulerPolicy() = default;
  // Writes the UEs to serve to out, the first one first.
  GSTACK_RT virtual void rank_dl(std::span<const UeSchedState>, SlotPoint,
                                 StaticVector<UeIndex, kMaxUe>& out) noexcept = 0;
  GSTACK_RT virtual void rank_ul(std::span<const UeSchedState>, SlotPoint,
                                 StaticVector<UeIndex, kMaxUe>& out) noexcept = 0;
};

class IPhyPort {  // the rings of phy.md 6.1 with the messages of 6.3
 public:
  // An element in ind_slot | a Control in ind_dl | l2_cmd while the cell is stopped (10.2)
  enum class Wake : uint8_t { Tick, Control, Command };
  virtual ~IPhyPort() = default;
  // false: the ring is full, an error of the design (phy.md 6.1).
  GSTACK_RT virtual bool send_control(const phy::PhyControlRequest&) noexcept = 0;  // phy_ctl
  // phy_dl: DlTti, UlDci and TxData in one element
  GSTACK_RT virtual bool send_dl(const phy::DlSlotRequest&) noexcept = 0;
  GSTACK_RT virtual bool send_ul(const phy::UlTtiRequest&) noexcept = 0;  // phy_ul
  // Fills the SlotIndication only for a Tick. Calling it again ends the tick; the stepped driver of
  // src/gnb relies on that.
  GSTACK_RT virtual Wake wait(phy::SlotIndication&) noexcept = 0;
  // ind_ul, ind_dl, ind_tx (SlotMissed), ind_rx, in this order. false: all are empty.
  GSTACK_RT virtual bool poll(phy::PhyIndication&) noexcept = 0;
  GSTACK_RT virtual void yield() noexcept = 0;  // at the end of a tick (2.1)
};

// === ran-up ===================================================================================

class IPdcpTx {  // of a DRB
 public:
  virtual ~IPdcpTx() = default;
  // With the SDAP header if the DRB has one. The window leaves 3 bytes in front and 4 behind.
  GSTACK_RT virtual void on_sdu(BufferPtr, uint32_t arrival_us) noexcept = 0;
  // Returns the bytes written to dl_sdu.
  GSTACK_RT virtual size_t pump(uint32_t budget_bytes) noexcept = 0;
  // The last pump() has ended because a call may only do so much: the next one goes on at once,
  // whatever this one has returned. false: it takes a status, an SDU or a tick() to get further.
  GSTACK_RT virtual bool work_left() const noexcept = 0;
  GSTACK_RT virtual void on_status(const RlcStatus&) noexcept = 0;  // Delivered, TxFill, Barrier
  // sn_bits, rlc_am, ROHC and the SDAP headers stay as they are.
  GSTACK_RT virtual void reconfigure(const PdcpConfig&) noexcept = 0;
  // Takes effect at the barrier (9.5).
  GSTACK_RT virtual void reestablish(uint16_t epoch, const SecurityConfig&) noexcept = 0;
  GSTACK_RT virtual uint16_t active_epoch() const noexcept = 0;
};
class IPdcpRx {  // of a DRB
 public:
  virtual ~IPdcpRx() = default;
  GSTACK_RT virtual void on_sdu(const RlcRxSdu&) noexcept = 0;  // data or barrier
  // The time of both directions: t-Reordering here, discardTimer in the sender.
  GSTACK_RT virtual void tick(uint64_t now_us) noexcept = 0;
  GSTACK_RT virtual void reconfigure(const PdcpConfig&) noexcept = 0;
  GSTACK_RT virtual void reestablish(uint16_t epoch, const SecurityConfig&) noexcept = 0;
  GSTACK_RT virtual uint16_t active_epoch() const noexcept = 0;
};
class IDrbSink {  // where the PDCP of the DRBs delivers; implemented by up
 public:
  virtual ~IDrbSink() = default;
  // In the order of COUNT, with the SDAP header. A gap in COUNT is a lost SDU (2.4.1); a new epoch
  // may start at 0 again (4.5).
  GSTACK_RT virtual void on_drb_sdu(const BearerId&, uint32_t count, BufferPtr) noexcept = 0;
  GSTACK_RT virtual void on_drb_integrity_failure(const BearerId&, uint32_t count) noexcept = 0;
  GSTACK_RT virtual void on_count_threshold(const BearerId&, uint32_t count) noexcept = 0;  // 4.5
};
struct DrbPdcp {
  IPdcpTx* tx;
  IPdcpRx* rx;
};
class IDrbPdcpFactory {  // the entities are allocated at start-up: max_ue * kMaxDrb
 public:
  virtual ~IDrbPdcpFactory() = default;
  // Both directions at once: the receiver hands status reports and ROHC feedback to the sender.
  // Two null pointers: none is left.
  GSTACK_RT virtual DrbPdcp open(const BearerId&, const PdcpConfig&, const SecurityConfig&,
                                 IDrbSink&) noexcept = 0;
  GSTACK_RT virtual void close(const DrbPdcp&) noexcept = 0;
};
class IFeedbackSink {
 public:
  virtual ~IFeedbackSink() = default;
  GSTACK_RT virtual void send_feedback(std::span<const uint8_t>) noexcept = 0;
};
class IHeaderCompressor {
 public:
  virtual ~IHeaderCompressor() = default;
  // Both return the size of the output; 0: error.
  GSTACK_RT virtual size_t compress(std::span<const uint8_t> ip,
                                    std::span<uint8_t> out) noexcept = 0;
  GSTACK_RT virtual size_t decompress(std::span<const uint8_t> in, std::span<uint8_t> ip,
                                      IFeedbackSink&) noexcept = 0;
  GSTACK_RT virtual void on_feedback(std::span<const uint8_t>) noexcept = 0;
  GSTACK_RT virtual void reset() noexcept = 0;
};
class ISdap {  // the SDAP entities of all PDU sessions (5)
 public:
  virtual ~ISdap() = default;
  GSTACK_RT virtual void set_drb(UeKey, PduSessionId, DrbId,
                                 const SdapConfig&) noexcept = 0;  // AddDrb, ModifyDrb
  GSTACK_RT virtual void remove_drb(UeKey, PduSessionId, DrbId) noexcept = 0;
  // Puts the DL header in front if the DRB has one. The default DRB for a QFI without a DRB of its
  // own; 0: the session has no DRB, and the SDU is as it was.
  GSTACK_RT virtual DrbId map_dl(UeKey, PduSessionId, Qfi, BufferPtr& sdu) noexcept = 0;
  // Cuts the UL header off. nullopt: to be dropped, a control PDU or a QFI the DRB does not carry.
  GSTACK_RT virtual std::optional<Qfi> map_ul(UeKey, PduSessionId, DrbId,
                                              BufferPtr& sdu) noexcept = 0;
};
struct GtpRxItem {  // the TEID is resolved, the window starts after the GTP-U header
  UeKey ue;
  PduSessionId session;
  Qfi qfi;
  BufferPtr sdu;
};
struct GtpTxItem {
  UeKey ue;
  PduSessionId session;
  Qfi qfi;
  BufferView sdu;
};
class IN3Sink {
 public:
  virtual ~IN3Sink() = default;
  GSTACK_RT virtual void on_error_indication(UeKey, PduSessionId) noexcept = 0;
  GSTACK_RT virtual void on_path_failure(const IpAddress& peer) noexcept = 0;
};
class IN3Port {
 public:
  virtual ~IN3Port() = default;
  // ModifySession: remove_tunnel(), then add_tunnel(). false: there is no room.
  GSTACK_RT virtual bool add_tunnel(UeKey, PduSessionId, const GtpTunnel& ul,
                                    uint32_t dl_teid) noexcept = 0;
  GSTACK_RT virtual void remove_tunnel(UeKey, PduSessionId) noexcept = 0;
  // One batch; returns the number of items. Answers Echo and faulty messages itself, so 0 does not
  // mean that the socket is empty.
  GSTACK_RT virtual size_t receive(std::span<GtpRxItem> out) noexcept = 0;
  GSTACK_RT virtual void send(std::span<const GtpTxItem>) noexcept = 0;
  GSTACK_RT virtual void tick(uint64_t now_us) noexcept = 0;  // supervision of the paths (7.3)
  // The socket, for the epoll of ran-up (11), level-triggered because of receive().
  GSTACK_RT virtual int fd() const noexcept = 0;
};

// === ran-cp ===================================================================================

class ISrbSink {
 public:
  virtual ~ISrbSink() = default;
  virtual void on_srb_sdu(UeKey, Lcid, const BufferView&) = 0;  // verified RRC message, in order
  virtual void on_srb_integrity_failure(UeKey, Lcid) = 0;
  // SRB1 only, between the SecurityModeCommand and the first message that is protected: one without
  // protection, from before the UE had the keys. Its MAC-I is zero (TS 38.323 V17.5.0 6.3.4). true:
  // a UE may send this one so (TS 38.331 V17.18.0 B.1), and it counts as received. false: an
  // integrity failure, which is reported next. Must not re-establish the SRB.
  virtual bool on_srb_unprotected(UeKey, Lcid, const BufferView&) { return false; }
  // The SRB waits for a message that cannot arrive any more: too many wait behind it. Once per
  // epoch.
  virtual void on_srb_stuck(UeKey ue, Lcid lcid) = 0;
};
// One for each SRB. The sink may call it back from on_srb_sdu(), but must not destroy it there:
// more SDUs can follow.
class ISrbPdcp {
 public:
  virtual ~ISrbPdcp() = default;
  // Writes dl_srb. The window leaves 2 bytes in front of the message and 4 behind it. Returns the
  // PDCP SN, which L2Event::SrbDelivered refers to.
  virtual uint32_t send(BufferPtr rrc_pdu) = 0;
  virtual void on_sdu(const RlcRxSdu&) = 0;  // ul_srb: data or barrier
  // COUNT goes on in both.
  virtual void set_tx_security(const SecurityConfig&) = 0;  // SMC: integrity, then cipher (6.4)
  // From the next SDU in the order of COUNT: the cipher after SMComplete.
  virtual void set_rx_security(const SecurityConfig&) = 0;
  // COUNT starts at 0. true: key refresh, both directions keep the old key and epoch until the
  // barrier; false: re-establishment, at once, and a refresh that waits is void (9.5).
  virtual void reestablish(uint16_t epoch, const SecurityConfig&, bool at_barrier) = 0;
};
class ISrbPdcpFactory {
 public:
  virtual ~ISrbPdcpFactory() = default;
  // Starts without security.
  virtual std::unique_ptr<ISrbPdcp> create(const BearerId&, ISrbSink&) = 0;
};

class IRrc : public ISrbSink {
 public:
  // RRC may answer through INgap before it returns.
  virtual void on_ngap(const NgapToRrc&) = 0;
  virtual void on_l2(const L2Event&) = 0;       // also UlCcch
  virtual void on_ul_srb(const RlcRxSdu&) = 0;  // ul_srb, for the ISrbPdcp of the bearer
  virtual void on_up(const UpEvent&) = 0;
  // Guard times, inactivity, merging of paging records
  virtual void tick(uint64_t now_us) = 0;
  // From src/gnb, by the state of the radio (platform.md 1.3)
  virtual void set_radio(bool available) = 0;  // false: it is about to stop
  // false: degraded. The cell stays up and random access open, but every RRCSetupRequest gets an
  // RRCReject; an RRCReestablishmentRequest is served.
  virtual void set_admission(bool allowed) = 0;
};

// NGAP knows a UE from initial_ue() to context_released(). It never calls IRrc::on_ngap() from
// inside one of these methods.
class INgap {
 public:
  virtual ~INgap() = default;
  virtual void initial_ue(const InitialUeInfo&) = 0;
  virtual void uplink_nas(UeKey, std::span<const uint8_t>) = 0;
  virtual void nas_not_delivered(UeKey, std::span<const uint8_t>, NgapCause) = 0;
  virtual void radio_capability(UeKey, std::span<const uint8_t> container) = 0;
  virtual void capability_check_result(UeKey, bool ims_voice_supported) = 0;
  virtual void context_setup_result(const ContextSetupResult&) = 0;
  virtual void context_modification_result(const ContextModificationResult&) = 0;
  virtual void session_setup_result(const SessionSetupResult&) = 0;
  virtual void session_modify_result(const SessionModifyResult&) = 0;
  virtual void session_release_result(const SessionReleaseResult&) = 0;
  virtual void session_notify(const SessionNotify&) = 0;
  virtual void request_release(UeKey, NgapCause, std::span<const PduSessionId> active) = 0;
  // The UE is gone. Release Complete if the AMF asked for it with ContextReleaseCommand.
  virtual void context_released(UeKey, std::span<const PduSessionId> released) = 0;
};

}  // namespace gstack::ran
