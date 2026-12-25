#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <utility>
#include <vector>

#include "ran/api/interfaces.h"
#include "ran/rlc/am_entity.h"

namespace gstack::ran {

// An independent reading of TS 38.322 V17.4.0 for AM. It stands between an entity and its user,
// makes every step itself in the words of the standard (numbers in the source are its clauses), on
// containers where every byte has its own flag and with the modulo arithmetic of 7.1, and compares
// after each call all state variables, timers and counters, and every PDU bit by bit in its
// meaning. It uses nothing from src/ran/rlc but the state it checks. The process aborts at the
// first difference, so tests and fuzz targets can both use it.
//
// Where the standard leaves a choice, it holds the entity to ran-protocols.md 3. Of the limits of
// the entity it knows those of the receiving side. A test keeps the parts that are pending for
// retransmission below 128, and has 128 blocks of each size: 64 SDUs in parts for the one UE.
class AmAuditor final : public IRlcEntity, public IRlcSink {
 public:
  // tx_window: 0 for AM_Window_Size. max_sdu_bytes: what a block for UL SDUs holds.
  AmAuditor(const RlcConfig& config, uint32_t tx_window, uint32_t max_sdu_bytes, IRlcSink& sink);
  // The entity was opened with this object as its sink.
  void attach(IRlcEntity* entity);

  uint32_t pending_bytes(SlotPoint slot) const noexcept override;
  std::optional<uint32_t> head_arrival_us() const noexcept override;
  size_t pull_pdu(std::span<uint8_t> out, SlotPoint slot) noexcept override;
  void on_pdu(const BufferView& pdu, SlotPoint slot) noexcept override;
  void push_sdu(const RlcSdu& sdu) noexcept override;
  void tick(SlotPoint slot) noexcept override;
  uint32_t discard_expired(uint32_t now_us) noexcept override;
  void reconfigure(const RlcConfig& config) noexcept override;
  void reestablish(uint16_t epoch) noexcept override;

  bool on_sdu(const RlcRxSdu& sdu) noexcept override;
  bool on_status(const RlcStatus& status) noexcept override;
  void on_max_retx(const BearerId& bearer) noexcept override;

  uint64_t checks() const noexcept { return checks_; }
  uint64_t retransmitted_bytes() const noexcept { return retransmitted_bytes_; }
  // Everything that was pushed has been acknowledged, and it was reported.
  bool all_delivered() const noexcept;

 private:
  static constexpr uint32_t kMaxStatusBytes = 2048;  // not in the standard: ours
  using Sn = uint32_t;
  struct TxSdu {
    std::vector<uint8_t> bytes;
    uint32_t pdcp_sn = 0, arrival_us = 0;
    std::vector<bool> submitted, pending;  // per byte: to lower layers, for retransmission
    size_t n_pending = 0;                  // of them true
    std::optional<uint32_t> retx_count;
    bool acked = false;
  };
  struct RxSdu {
    std::vector<bool> received;  // per byte, up to the last one that has come
    std::vector<uint8_t> bytes;
    std::optional<uint32_t> size;  // from the last segment
    bool complete = false;
  };
  struct Amd {
    bool p;
    unsigned si;
    Sn sn;
    uint32_t so;
    std::span<const uint8_t> data;
  };
  struct StatusSet {
    Sn nack_sn = 0;
    std::optional<uint32_t> range;
    std::optional<uint32_t> so_start, so_end;
  };
  struct Status {
    Sn ack_sn = 0;
    std::vector<StatusSet> sets;
  };
  // Something that is missing: SDUs as a whole, or bytes of one. SDUs as distance to RX_Next.
  struct Missing {
    uint32_t first = 0, n_sdus = 0;
    std::optional<std::pair<uint32_t, uint32_t>> bytes;  // SOstart, SOend
    friend bool operator==(const Missing&, const Missing&) = default;
  };
  struct Timer {
    std::optional<int64_t> expiry;
    void start(int64_t now, uint32_t ms) { expiry = now + int64_t{ms} * 2; }
    bool running() const { return expiry.has_value(); }
  };

  Sn mod(int64_t value) const;
  uint32_t am_window_size() const { return modulus_ / 2; }
  uint32_t tx_offset(Sn sn) const { return mod(int64_t{sn} - tx_next_ack_); }
  uint32_t rx_offset(Sn sn) const { return mod(int64_t{sn} - rx_next_); }
  int64_t now(SlotPoint slot);

  std::optional<Amd> parse_amd(std::span<const uint8_t> pdu) const;
  std::optional<Status> parse_status(std::span<const uint8_t> pdu) const;

  // Transmitting side
  bool transmission_buffer_empty() const;
  bool retransmission_buffer_empty() const;
  bool no_new_sdu_can_be_transmitted() const;
  std::optional<Sn> highest_submitted() const;
  void set_pending(TxSdu& sdu, uint32_t from, uint32_t to, bool pending);
  void consider_for_retransmission(Sn sn, uint32_t from, uint32_t to, std::set<Sn>& incremented);
  void check_amd_out(const Amd& pdu, size_t room, int64_t slot);
  void receive_status(const Status& status);
  bool status_is_valid(const Status& status) const;

  // Receiving side
  bool is_complete(Sn sn) const;
  bool missing_before_last_received(Sn sn) const;
  bool make_room(Sn sn);
  void delay_poll(Sn sn);
  Sn next_not_complete(Sn sn) const;  // the first one from sn on
  void receive_amd(const Amd& pdu, int64_t slot);
  void maybe_start_reassembly(Sn first_missing, int64_t slot);
  void check_status_out(const Status& status, size_t size, size_t room, int64_t slot);
  std::vector<Missing> all_missing() const;  // before RX_Highest_Status, in the order of 5.3.4
  uint32_t full_status_bytes() const;        // as far as it fits into kMaxStatusBytes
  bool may_put_off_status(SlotPoint slot) const;

  void compare(const char* after);
  void require(bool holds, const char* what) const;

  RlcConfig config_;
  const uint32_t modulus_;
  const uint32_t tx_window_;
  const uint32_t max_sdu_bytes_;
  IRlcSink& sink_;
  rlc::AmEntity* entity_ = nullptr;
  uint64_t checks_ = 0, retransmitted_bytes_ = 0;
  std::optional<SlotPoint> last_slot_;
  int64_t slot_count_ = 0;

  // 7.1, transmitting side
  Sn tx_next_ack_ = 0, tx_next_ = 0, poll_sn_ = 0;
  uint32_t pdu_without_poll_ = 0, byte_without_poll_ = 0;
  Timer t_poll_retransmit_;
  bool poll_after_expiry_ = false;
  std::map<Sn, TxSdu> tx_;     // submitted, completely or in part
  size_t n_pending_ = 0;       // bytes, of all of them
  std::deque<TxSdu> waiting_;  // not submitted; an SDU gets its SN with its first PDU
  bool max_retx_expected_ = false, max_retx_seen_ = false;
  std::optional<uint32_t> delivered_, delivered_seen_;

  // 7.1, receiving side
  Sn rx_next_ = 0, rx_next_status_trigger_ = 0, rx_highest_status_ = 0, rx_next_highest_ = 0;
  Timer t_reassembly_, t_status_prohibit_;
  std::map<Sn, RxSdu> rx_;
  std::set<Sn> delayed_polls_;
  bool status_triggered_ = false;
  uint32_t status_pdus_in_slot_ = 0;
  std::optional<int64_t> status_slot_;
  mutable std::optional<SlotPoint> budget_slot_;
  mutable uint32_t status_work_ = 0;  // in budget_slot_, at most

  // What the entity has done during the call that is being checked
  std::optional<std::vector<uint8_t>> sdu_offered_;
  bool sdu_taken_ = false;
};

}  // namespace gstack::ran
