#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "common/buffer/buffer_ptr.h"
#include "common/rt/rt_path.h"
#include "ran/api/interfaces.h"
#include "ran/api/rings.h"
#include "ran/pdcp/counters.h"
#include "ran/pdcp/packet_pools.h"
#include "ran/pdcp/pdcp.h"
#include "ran/pdcp/pdu.h"
#include "ran/pdcp/protection.h"
#include "ran/pdcp/reorder_window.h"

// The PDCP entity of a DRB: sender and receiver, and what all of them share. Everything here
// belongs to one thread, ran-up.
namespace gstack::ran::pdcp {

// The sender keeps this much in RLC and in the ring to it: 153.9 Mb/s * 2 ms / 8 * 2
// (ran-protocols.md 4.2).
inline constexpr uint32_t kRlcFillTarget = 77'000;
// Time for ran-cp to change the key before COUNT ends (4.5).
inline constexpr uint32_t kCountThreshold = UINT32_MAX - (1U << 20) + 1;

// What one call may do. All DRBs share ran-up, so a call has to end within about 0.2 ms on an E
// core whatever the UE has done; the rest is left to the next call (ran-protocols.md 9.5, 11). A
// unit is about 5 ns of the slowest algorithms, NEA1 and NIA1.
class Work {
 public:
  explicit Work(int32_t units = 28'000) noexcept : left_(units) {}

  bool done() const noexcept { return left_ <= 0; }
  void crypt(size_t bytes) noexcept { left_ -= static_cast<int32_t>(bytes) + 256; }
  void release() noexcept { left_ -= 32; }  // of a buffer, with a cache miss
  void visit() noexcept { left_ -= 4; }     // of an SDU in a list

 private:
  int32_t left_;
};
// SDUs for the sink in one call. It makes a packet for the N3 socket of each.
inline constexpr uint32_t kDeliveriesPerCall = 256;

// The producer's end of dl_sdu.
class DlSduPort {
 public:
  explicit DlSduPort(DlSduRing& ring) noexcept : ring_(ring), capacity_(ring.free_slots()) {}

  GSTACK_RT size_t free_slots() const noexcept { return ring_.free_slots(); }
  // Needs a free slot.
  GSTACK_RT void push(const RlcSdu& sdu) noexcept;
  uint64_t pushed() const noexcept { return pushed_; }
  // How many of them ran-slot has taken so far.
  GSTACK_RT uint64_t popped() const noexcept { return pushed_ - (capacity_ - ring_.free_slots()); }

 private:
  DlSduRing& ring_;
  size_t capacity_;
  uint64_t pushed_ = 0;
};

// The places for SDUs here and in RLC, as many as there may be blocks of each pool. A DRB that gets
// more than it can send would take all of them, and then the N3 port drops the packets of every UE.
// So a DRB gets one of the shared places only while it has no more of them than are left: n DRBs
// that fill up together end up with 1 / (n + 1) of them each. DRBs that fill up one after the other
// and give nothing back take half of the rest each, until nothing is left. So every open DRB has
// some places of its own that nobody else gets (ran-protocols.md 4.2). Counted for both pools.
class TxBuffers {
 public:
  using PerPool = std::array<uint32_t, 2>;  // pkt_up, pkt_up_large

  static constexpr PerPool kOwn{16, 1};
  // Internet, IMS signalling, voice and video of every UE (6.8.1). Shared places for as many DRBs
  // to be opened do not count as left. pkt_up_large is too small for all DRBs: so many have a place
  // there.
  static constexpr uint32_t kUsualDrbs = kMaxUe * 4;

  // Of one DRB
  struct Share {
    PerPool held{};  // places with an SDU
    PerPool own{};   // up to kOwn
  };

  // drbs: that are open at the same time, at most
  TxBuffers(size_t small, size_t large, size_t drbs) noexcept;

  // Before the first take(). If there is no room left, take() makes up for it later.
  GSTACK_RT void open(Share& share) noexcept;
  // After everything was given back
  GSTACK_RT void close(Share& share) noexcept;

  // false: the DRB has its share.
  GSTACK_RT bool take(bool large, Share& share) noexcept {
    uint32_t& held = share.held[large];
    uint32_t& own = share.own[large];
    if (held >= own) {
      Part& part = parts_[large];
      if (own < kOwn[large] && part.left != 0 && part.to_own != 0) {
        part.give_own(own, 1);
      } else {
        const uint32_t kept = std::min(part.to_own, part.usual);
        if (part.left <= kept || held - own > part.left - kept) {
          return false;
        }
        --part.left;
      }
    }
    ++held;
    return true;
  }
  GSTACK_RT void give(bool large, Share& share) noexcept {
    if (share.held[large]-- > share.own[large]) {
      ++parts_[large].left;
    }
  }

 private:
  struct Part {
    uint32_t left;    // shared places without an SDU
    uint32_t to_own;  // so many more can become the own ones of DRBs
    uint32_t usual;   // how many of them have to be left

    GSTACK_RT void give_own(uint32_t& own, uint32_t n) noexcept {
      own += n;
      left -= n;
      to_own -= n;
    }
  };

  std::array<Part, 2> parts_{};
};
static_assert(TxBuffers::kOwn[0] * DrbPdcpLimits{}.drbs <= DrbPdcpLimits{}.tx_sdus);
static_assert(size_t{TxBuffers::kOwn[1]} * TxBuffers::kUsualDrbs <= DrbPdcpLimits{}.tx_large_sdus);

// The SDUs of all senders.
struct TxNode {
  BufferPtr sdu;  // without PDCP header until it has a COUNT; empty: a status report confirmed it
  uint32_t next = 0;
  uint32_t arrival_us = 0;
  uint8_t key = 0;     // index of the keys that the PDU is protected with
  bool large = false;  // which place it has (TxBuffers), also without SDU
};
class TxNodes {
 public:
  static constexpr uint32_t kNone = UINT32_MAX;

  explicit TxNodes(size_t count);
  GSTACK_RT uint32_t take() noexcept;  // kNone: none is left
  GSTACK_RT void give(uint32_t node) noexcept;
  GSTACK_RT TxNode& operator[](uint32_t node) noexcept { return nodes_[node]; }

 private:
  std::vector<TxNode> nodes_;
  uint32_t free_ = kNone;
};
class TxQueue {
 public:
  explicit TxQueue(TxNodes& nodes) noexcept : nodes_(nodes) {}
  uint32_t front() const noexcept { return head_; }  // TxNodes::kNone: empty
  GSTACK_RT void push(uint32_t node) noexcept;
  GSTACK_RT uint32_t pop() noexcept;               // not empty; the node is the caller's
  GSTACK_RT void append(TxQueue& other) noexcept;  // which is empty then

 private:
  TxNodes& nodes_;
  uint32_t head_ = TxNodes::kNone, tail_ = TxNodes::kNone;
};

struct DrbEntity;

struct DrbShared {
  DrbShared(PdcpSide own_side, const DrbPdcpResources& resources, const DrbPdcpLimits& limits);

  // Gives back what closed DRBs have left behind.
  GSTACK_RT void drain(Work& work) noexcept;

  PdcpSide side;
  DlSduPort out;
  PacketPools packets;
  ICompressorSource* compressors;
  Counters counters;
  TxNodes nodes;
  TxBuffers tx_buffers;
  ReorderPages pages;
  HeldBlocks held;
  size_t copies = 0, max_copies;              // of SDUs in the pages
  std::array<uint8_t, kMaxSduBytes> scratch;  // output of the compressor
  // Entities that are not open: without SDUs, and with SDUs of the DRB they were
  std::vector<DrbEntity*> idle, draining;
};

// What both directions of an entity need to know about it.
struct DrbSetup {
  BearerId bearer{};
  PdcpConfig config{};
  IDrbSink* sink = nullptr;
  IHeaderCompressor* compressor = nullptr;  // nullptr: no ROHC
  // The initial value of TX_NEXT, RX_NEXT and RX_DELIV; anything but 0 is for tests.
  uint32_t first_count = 0;
};

class DrbRx;

class DrbTx final : public IPdcpTx, public IFeedbackSink {
 public:
  DrbTx(DrbShared& shared, const DrbRx& rx) noexcept
      : shared_(shared), rx_(rx), queue_(shared.nodes), sent_(shared.nodes), lost_(shared.nodes) {}

  GSTACK_RT void open(const DrbSetup& setup, const SecurityConfig& security) noexcept;
  GSTACK_RT void close() noexcept;
  GSTACK_RT bool drain(Work& work, bool wait_for_rlc) noexcept;

  GSTACK_RT void on_sdu(BufferPtr sdu, uint32_t arrival_us) noexcept override;
  // Stays within the budget: an SDU that is larger waits for the next call. Does not always use it
  // up (Work).
  GSTACK_RT size_t pump(uint32_t budget_bytes) noexcept override;
  GSTACK_RT bool work_left() const noexcept override { return work_left_; }
  GSTACK_RT void on_status(const RlcStatus& status) noexcept override;
  GSTACK_RT void reconfigure(const PdcpConfig& config) noexcept override;
  GSTACK_RT void reestablish(uint16_t epoch, const SecurityConfig& security) noexcept override;
  GSTACK_RT uint16_t active_epoch() const noexcept override { return bearer_.epoch; }

  // From the receiver of the same entity
  GSTACK_RT void tick(uint64_t now_us, Work& work) noexcept;
  GSTACK_RT void on_status_report(std::span<const uint8_t> pdu) noexcept;
  GSTACK_RT void send_feedback(std::span<const uint8_t> feedback) noexcept override;

 private:
  static constexpr size_t kBatch = 4;    // Protection::protect()
  static constexpr size_t kKeySets = 4;  // 9.5
  struct Batch;

  Channel channel() const noexcept;
  bool may_send() const noexcept;
  size_t pdu_bytes(uint32_t node) const noexcept;
  bool expired(uint32_t node) const noexcept;
  bool was_received(uint32_t count) const noexcept;
  void drop_expired(Work& work) noexcept;
  bool in_rlc(uint32_t node) const noexcept;
  void give(uint32_t node) noexcept;
  bool give_all(TxQueue& queue, Work& work, bool wait_for_rlc) noexcept;
  uint32_t rlc_fill() noexcept;
  size_t send(uint32_t budget_bytes, Work& work) noexcept;
  void collect(Batch& batch, uint32_t budget_bytes, Work& work) noexcept;
  bool compress(uint32_t node) noexcept;
  void add_header(uint32_t node, uint32_t count) noexcept;
  void submit(const Batch& batch) noexcept;
  void push(BufferRef pdu, uint32_t pdcp_sn, uint32_t arrival_us) noexcept;
  size_t send_control(BufferPtr pdu) noexcept;
  void release_delivered(Work& work) noexcept;
  void enter_epoch(uint16_t epoch, const Protection& keys) noexcept;
  std::optional<uint8_t> unused_keys() const noexcept;
  bool vacate_keys(Work& work) noexcept;
  void uncover(uint32_t node, uint32_t count) noexcept;
  void unset_key(uint32_t node) noexcept;
  void check_threshold() noexcept;

  DrbShared& shared_;
  const DrbRx& rx_;
  IDrbSink* sink_ = nullptr;
  IHeaderCompressor* compressor_ = nullptr;
  BearerId bearer_{};
  PdcpConfig config_{};
  SnFormat sn_{12};

  // The keys that SDUs in sent_ are protected with. A set is wiped when it has no SDU any more.
  std::array<Protection, kKeySets> keys_;
  std::array<uint32_t, kKeySets> key_users_{};
  uint8_t key_ = 0;                      // the present set
  uint8_t vacate_ = 0;                   // the set that vacate_keys() makes free
  uint32_t vacate_at_ = TxNodes::kNone;  // no SDU before this one has it; kNone: not at work
  uint32_t vacate_count_ = 0;            // COUNT of vacate_at_
  PendingKeys pending_;

  TxQueue queue_;  // without COUNT
  TxQueue sent_;   // the SDUs from head_ to TX_NEXT - 1; UM keeps them for share_ only
  TxQueue lost_;   // UM: from before the last barrier, until RLC gives them up
  TxBuffers::Share share_;
  uint32_t resend_ = TxNodes::kNone;  // the one with COUNT submit_; kNone: submit_ = tx_next_
  BufferPtr report_;                  // status report of the UE, while SDUs are sent again

  uint32_t first_count_ = 0;
  uint32_t head_ = 0;       // COUNT of the first SDU in sent_; behind delivered_ for a while (Work)
  uint32_t delivered_ = 0;  // the first COUNT that the UE is not known to have
  uint32_t submit_ = 0;     // the next COUNT for RLC; behind TX_NEXT after a re-establishment
  uint32_t tx_next_ = 0;    // TX_NEXT

  uint32_t reported_fill_ = 0;      // RlcStatus::TxFill
  uint32_t ring_bytes_ = 0;         // pushed and perhaps not taken by ran-slot yet
  uint64_t ring_mark_ = 0;          // shared_.out.pushed() after the last of them
  std::optional<uint32_t> now_us_;  // of the last tick(), low 32 bits
  bool report_due_ = false;
  bool threshold_reported_ = false;
  bool work_left_ = false;
};

class DrbRx final : public IPdcpRx {
 public:
  DrbRx(DrbShared& shared, DrbTx& tx) noexcept : shared_(shared), tx_(tx), window_(shared.pages) {}

  GSTACK_RT void open(const DrbSetup& setup, const SecurityConfig& security) noexcept;
  // Delivers what waits, up to kDeliveriesPerCall.
  GSTACK_RT void close() noexcept;
  GSTACK_RT bool drain(Work& work) noexcept;

  GSTACK_RT void on_sdu(const RlcRxSdu& sdu) noexcept override;
  GSTACK_RT void tick(uint64_t now_us) noexcept override;
  GSTACK_RT void reconfigure(const PdcpConfig& config) noexcept override;
  GSTACK_RT void reestablish(uint16_t epoch, const SecurityConfig& security) noexcept override;
  GSTACK_RT uint16_t active_epoch() const noexcept override { return bearer_.epoch; }

  // Of what was received up to now (TS 38.323 5.4.1). An empty pointer if there is no buffer.
  GSTACK_RT BufferPtr make_status_report() const noexcept;

 private:
  static constexpr uint64_t kNotSet = 0, kNever = UINT64_MAX;
  struct Epoch {
    uint16_t epoch;
    Protection keys;
  };

  Channel channel() const noexcept;
  void on_barrier(const Epoch& next, uint32_t& deliveries) noexcept;
  void enter_epoch(const Epoch& next) noexcept;
  void on_control_pdu(std::span<const uint8_t> pdu) noexcept;
  void on_data_pdu(BufferPtr pdu, uint32_t& deliveries) noexcept;
  void receive(uint32_t count, BufferPtr sdu, uint32_t& deliveries) noexcept;
  bool store(uint32_t count, BufferPtr& sdu, bool urgent) noexcept;
  BufferPtr take(uint32_t count) noexcept;
  void hand_over(uint32_t& deliveries) noexcept;
  void deliver(uint32_t count, BufferPtr sdu) noexcept;
  BufferPtr decompress(std::span<const uint8_t> sdu) noexcept;
  void update_reordering() noexcept;
  void start_reordering() noexcept;
  void check_threshold() noexcept;

  DrbShared& shared_;
  DrbTx& tx_;
  IDrbSink* sink_ = nullptr;
  IHeaderCompressor* compressor_ = nullptr;
  BearerId bearer_{};
  PdcpConfig config_{};
  SnFormat sn_{12};
  Protection keys_;
  PendingKeys pending_;
  // UM: the barrier has come, but the sink does not have all SDUs from before it.
  std::optional<Epoch> next_epoch_;
  ReorderWindow window_;
  uint32_t first_count_ = 0;
  uint32_t rx_next_ = 0, rx_deliv_ = 0, rx_reord_ = 0;  // RX_NEXT, RX_DELIV, RX_REORD
  // What is in the window from here to RX_DELIV waits for nothing but the next call
  // (kDeliveriesPerCall).
  uint32_t handed_over_ = 0;
  bool reordering_ = false;  // t-Reordering is running
  // Set by the tick() after the start: on_sdu() does not know the time, and the timer must not
  // expire early.
  uint64_t deadline_us_ = kNotSet;
  bool status_report_seen_ = false;
  bool threshold_reported_ = false;
};

struct DrbEntity {
  explicit DrbEntity(DrbShared& shared) noexcept : tx(shared, rx), rx(shared, tx) {}
  DrbEntity(const DrbEntity&) = delete;
  DrbEntity& operator=(const DrbEntity&) = delete;
  ~DrbEntity() = default;

  GSTACK_RT void open(const DrbSetup& setup, const SecurityConfig& security) noexcept;
  GSTACK_RT void close() noexcept;
  // After close() and before the next open(): gives back the SDUs. false: not all of them yet.
  // wait_for_rlc: only those that RLC has given up, too; the others are not free yet.
  GSTACK_RT bool drain(Work& work, bool wait_for_rlc) noexcept {
    const bool rx_done = rx.drain(work);
    return tx.drain(work, wait_for_rlc) && rx_done;
  }

  DrbTx tx;
  DrbRx rx;
  IHeaderCompressor* compressor = nullptr;
  bool in_use = false;
};

}  // namespace gstack::ran::pdcp
