#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "common/buffer/buffer_ptr.h"
#include "common/rt/rt_path.h"
#include "common/time/slot_point.h"
#include "common/types.h"
#include "ran/api/interfaces.h"
#include "ran/api/types.h"
#include "ran/api/ue_config.h"
#include "ran/rlc/am_pdu.h"
#include "ran/rlc/sdu_assembly.h"
#include "ran/rlc/slot_timer.h"
#include "ran/rlc/status_budget.h"

namespace gstack::ran::rlc {

struct AmRxState {  // TS 38.322 V17.4.0 7.1, as sequence numbers
  uint32_t rx_next, rx_highest_status, rx_next_highest;
  uint32_t rx_next_status_trigger;  // has a meaning while t-Reassembly runs
  bool reassembly_running, status_triggered, status_prohibit_running;
};

// Receiving side of an AM entity (TS 38.322 V17.4.0 5.2.3.2, 5.3.4). SDUs are counted as in AmTx.
//
// The window has the full AM_Window_Size, for the peer uses all of it. An SDU leaves for PDCP as
// soon as it is complete; what stays is one bit.
class AmRx {
 public:
  // A STATUS PDU gets no longer, whatever its room is. It reports a hundred lost transport blocks
  // (a gap of 4 bytes and two SDUs in parts with 7 each); only a peer that means harm makes more
  // gaps. ACK_SN tells the peer how far the report goes.
  static constexpr uint32_t kMaxStatusBytes = 2048;

  void open(const AssemblyPools& pools, StatusBudget& budget, const RlcConfig& config) noexcept;
  // Gives all buffers back and starts anew.
  GSTACK_RT void reset() noexcept;
  GSTACK_RT void reconfigure(const RlcConfig& config) noexcept { config_ = config; }

  // Without room for a segment, or if the sink takes no SDU, the PDU is discarded: no STATUS PDU
  // acknowledges it and the peer sends it again. Its poll is answered all the same. The peer may
  // have nothing else to send, and only the report tells it what would make room.
  GSTACK_RT void on_data_pdu(const BufferView& pdu, const AmdHeader& header, SlotPoint slot,
                             const BearerId& bearer, IRlcSink& sink) noexcept;
  GSTACK_RT void tick(SlotPoint slot) noexcept;

  // Whether time or MAC has anything to do here: false until the next PDU.
  GSTACK_RT bool is_busy() const noexcept {
    return reassembly_.running() || status_prohibit_.running() || status_triggered_;
  }

  // Size of the STATUS PDU that can go out in the slot; 0: none, or the bearers before this one
  // have used up the budget of the slot.
  GSTACK_RT uint32_t status_bytes(SlotPoint slot) const noexcept;
  // 0: there is none to send.
  GSTACK_RT size_t pull_status(std::span<uint8_t> out, SlotPoint slot) noexcept;

  AmRxState state() const noexcept;

 private:
  static constexpr uint32_t kMaxWindow = 1U << 17;  // AM_Window_Size with an 18 bit SN (7.2)
  static constexpr size_t kMaxHeld = 64;

  struct Held {  // an SDU of which only a part is here
    uint64_t count;
    uint32_t assembly;
    uint32_t block_bytes;  // what its block holds
  };
  enum class Outcome : uint8_t { Invalid, Discarded, Stored, Completed };

  uint32_t sn_mask() const noexcept { return (1U << config_.sn_bits) - 1; }
  uint64_t window() const noexcept { return uint64_t{1} << (config_.sn_bits - 1); }

  Outcome take(uint64_t count, const BufferView& pdu, const AmdHeader& header,
               const BearerId& bearer, IRlcSink& sink) noexcept;
  Outcome take_segment(uint64_t count, std::span<const uint8_t> data, const AmdHeader& header,
                       const BearerId& bearer, IRlcSink& sink) noexcept;
  Held* find_held(uint64_t count) noexcept;
  void drop_held(Held* held) noexcept;
  bool give_up_last(uint64_t count, uint32_t bytes) noexcept;

  bool is_complete(uint64_t count) const noexcept;
  // First SDU in [from, to) that is complete, or that is not; to if there is none.
  template <bool kComplete>
  uint64_t find(uint64_t from, uint64_t to) const noexcept;
  void clear_complete(uint64_t from, uint64_t to) noexcept;
  // Whether bytes of the SDU are missing before the last one that has arrived. Not to be asked
  // about a complete SDU.
  bool has_gap(uint64_t count) const noexcept;
  void start_reassembly(uint64_t first_missing, SlotPoint slot) noexcept;
  void trigger_waiting_polls() noexcept;
  void trigger_status() noexcept { status_triggered_ = true; }

  void make_report() const noexcept;
  uint64_t write_missing(StatusWriter& out) const noexcept;

  AssemblyPools pools_{};
  StatusBudget* budget_ = nullptr;
  RlcConfig config_{};

  uint64_t rx_next_ = 0, rx_highest_status_ = 0, rx_next_highest_ = 0, rx_next_status_trigger_ = 0;
  SlotTimer reassembly_, status_prohibit_;
  bool status_triggered_ = false;

  // Whoever asks first makes the STATUS PDU; it stays until something else is missing.
  mutable uint32_t report_bytes_ = 0;    // 0: there is none
  mutable uint64_t last_turn_ = 0;       // StatusBudget
  mutable uint32_t words_searched_ = 0;  // for the present report

  // Polled SNs that are not below RX_Highest_Status yet, in ascending order. If there are too many,
  // only the highest of the last ones is kept: the report for it answers the others as well.
  StaticVector<uint64_t, 32> polls_;

  StaticVector<Held, kMaxHeld> held_;  // in ascending order
  uint64_t free_assemblies_ = ~uint64_t{0};
  std::array<SduAssembly, kMaxHeld> assemblies_;
  std::array<uint64_t, kMaxWindow / 64> complete_{};  // bit = count modulo the window
  mutable std::array<uint8_t, kMaxStatusBytes> report_{};
};

}  // namespace gstack::ran::rlc
