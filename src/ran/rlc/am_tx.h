#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "common/rt/rt_path.h"
#include "common/time/slot_point.h"
#include "common/types.h"
#include "ran/api/types.h"
#include "ran/api/ue_config.h"
#include "ran/rlc/am_pdu.h"
#include "ran/rlc/slot_timer.h"
#include "ran/rlc/tx_sdu_pool.h"

namespace gstack::ran::rlc {

// SDUs [64 n, 64 n + 64) of the transmitting window. One STATUS PDU can name thousands of SDUs, and
// a peer can send several of them in a slot: the state of an SDU is one bit in each of the words,
// so what is said again costs next to nothing. bit = count modulo 64.
struct alignas(kCacheLine) TxGroup {
  uint64_t acked;
  // Pending for retransmission: everything that was submitted of it, or what parts_ has of it.
  uint64_t whole, in_parts;
  std::array<uint8_t, 64> considered;  // for retransmission, how often: RETX_COUNT + 1, 0: never
  std::array<TxSduIndex, 64> sdu;
  std::array<uint16_t, 64> bytes;
};

struct AmTxState {  // TS 38.322 V17.4.0 7.1, as sequence numbers
  uint32_t tx_next_ack, tx_next, poll_sn;
  uint32_t pdu_without_poll, byte_without_poll;
  bool poll_retransmit_running;
};

// Transmitting side of an AM entity (TS 38.322 V17.4.0 5.2.3.1, 5.3.2, 5.3.3).
//
// SDUs are counted with 64 bits, and the low bits of the count are the SN: counts never wrap, so
// they compare without the modulus base of 7.1. All SDUs hang in one chain in the order of the
// counts: not acknowledged, partly sent, not sent.
class AmTx {
 public:
  // window: SDUs; it may be smaller than AM_Window_Size and then stalls earlier (ran-protocols.md
  // 3.5). groups: a power of two that holds them.
  void open(TxSduPool& pool, std::span<TxGroup> groups, uint32_t window,
            const RlcConfig& config) noexcept;
  // Puts all SDUs down and starts anew.
  GSTACK_RT void reset() noexcept;
  GSTACK_RT void reconfigure(const RlcConfig& config) noexcept { config_ = config; }

  GSTACK_RT void push(const RlcSdu& sdu) noexcept;
  // Bytes with headers that pull() can give now: without new data while the window is stalled, or
  // MAC would reserve resources for padding.
  GSTACK_RT uint32_t pending_bytes() const noexcept;
  GSTACK_RT std::optional<uint32_t> head_arrival_us() const noexcept;
  GSTACK_RT uint32_t fill_bytes() const noexcept { return new_bytes_; }  // of SDUs, not sent yet
  GSTACK_RT size_t pull(std::span<uint8_t> out, SlotPoint slot) noexcept;

  // Whether time or MAC has anything to do here: false until the next push() or STATUS PDU.
  GSTACK_RT bool is_busy() const noexcept {
    return poll_retransmit_.running() || delivered_ || next_new_ != kNoSdu || retx_pending() ||
           poll_has_no_pdu();
  }

  // Both return true if an SDU has reached maxRetxThreshold.
  GSTACK_RT bool on_status_pdu(std::span<const uint8_t> pdu) noexcept;
  GSTACK_RT bool tick(SlotPoint slot) noexcept;

  // PDCP SN of the last SDU of the unbroken run that is acknowledged, until it has been reported.
  GSTACK_RT std::optional<uint32_t> delivered() const noexcept { return delivered_; }
  GSTACK_RT void delivered_reported() noexcept { delivered_.reset(); }

  AmTxState state() const noexcept;

 private:
  struct Part {  // bytes [start, end) of an SDU
    uint64_t count;
    uint32_t start, end;
  };

  static constexpr uint64_t bit(uint64_t count) noexcept { return uint64_t{1} << (count % 64); }
  TxGroup& group(uint64_t count) noexcept { return groups_[count / 64 & (groups_.size() - 1)]; }
  const TxGroup& group(uint64_t count) const noexcept {
    return groups_[count / 64 & (groups_.size() - 1)];
  }
  bool is_acked(uint64_t count) const noexcept { return (group(count).acked & bit(count)) != 0; }
  uint32_t sdu_bytes(uint64_t count) const noexcept { return group(count).bytes[count % 64]; }
  uint32_t sn_mask() const noexcept { return (1U << config_.sn_bits) - 1; }
  // One behind the highest SN that was submitted, completely or in part.
  uint64_t submitted_end() const noexcept { return tx_next_ + (sent_ != 0 ? 1 : 0); }
  uint32_t submitted_bytes(uint64_t count) const noexcept {
    return count == tx_next_ ? sent_ : sdu_bytes(count);
  }
  bool stalled() const noexcept { return sent_ == 0 && tx_next_ - tx_next_ack_ >= window_; }
  bool retx_pending() const noexcept { return n_whole_ != 0 || !parts_.empty(); }
  bool nothing_to_send() const noexcept {
    return (next_new_ == kNoSdu || stalled()) && !retx_pending();
  }
  // t-PollRetransmit ran out while an SDU was pending for retransmission, and then a STATUS PDU has
  // acknowledged that one: 5.3.3.4 wants a poll, and only another retransmission can carry it.
  bool poll_has_no_pdu() const noexcept {
    return poll_due_ && nothing_to_send() && tx_next_ack_ != tx_next_;
  }

  size_t pull_retx(std::span<uint8_t> out, SlotPoint slot) noexcept;
  size_t pull_new(std::span<uint8_t> out, SlotPoint slot) noexcept;
  size_t write_pdu(const Part& part, bool poll, std::span<uint8_t> out, SlotPoint slot) noexcept;

  bool is_valid(StatusReader reader) const noexcept;
  // A group by its first count; bits: SDUs of it.
  void acknowledge(uint64_t from, uint64_t to) noexcept;
  void acknowledge_group(uint64_t group_count, uint64_t bits) noexcept;
  void advance() noexcept;

  // "Considered for retransmission" (5.3.2); [start, end) was submitted before.
  void retransmit(uint64_t count, uint32_t start, uint32_t end) noexcept;
  void retransmit_group(uint64_t group_count, uint64_t bits) noexcept;  // as a whole
  void check_retx_count(uint8_t considered) noexcept;
  void add_part(uint64_t count, uint32_t start, uint32_t end) noexcept;
  void make_whole(uint64_t count) noexcept;
  void drop_parts(uint64_t count) noexcept;
  Part* first_part(uint64_t count, uint32_t end) noexcept;
  void erase_parts(Part* first, const Part* last) noexcept;

  TxSduPool* pool_ = nullptr;
  std::span<TxGroup> groups_;
  RlcConfig config_{};
  uint64_t window_ = 0;

  uint64_t tx_next_ack_ = 0, tx_next_ = 0, poll_count_ = 0;
  uint32_t pdu_without_poll_ = 0, byte_without_poll_ = 0;
  SlotTimer poll_retransmit_;
  bool poll_due_ = false;  // t-PollRetransmit has expired; the next PDU polls

  TxSduIndex first_ = kNoSdu, last_ = kNoSdu;  // the chain
  TxSduIndex next_new_ = kNoSdu;               // the first SDU not sent completely
  uint32_t sent_ = 0;                          // bytes of it
  uint32_t new_bytes_ = 0, n_new_ = 0;

  uint64_t retx_from_ = 0;  // no SDU before it is pending for retransmission
  uint32_t n_whole_ = 0, retx_bytes_ = 0;
  uint64_t counted_ = 0;  // the last SDU whose RETX_COUNT this STATUS PDU has raised
  bool max_retx_ = false;

  std::optional<uint32_t> delivered_;

  // The retransmission buffer. SDUs that are lost as a whole are only marked in their group, so a
  // NACK range costs little; parts of SDUs are here, in ascending order. A lost transport block
  // leaves two parts. If the list is full, SDUs at its end are sent again as a whole.
  StaticVector<Part, 128> parts_;
};

}  // namespace gstack::ran::rlc
