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
#include "ran/rlc/sdu_assembly.h"
#include "ran/rlc/slot_timer.h"
#include "ran/rlc/um_pdu.h"

namespace gstack::ran::rlc {

struct UmRxState {  // TS 38.322 V17.4.0 7.1, as sequence numbers
  uint32_t rx_next_reassembly, rx_next_highest;
  uint32_t rx_timer_trigger;  // has a meaning while t-Reassembly runs
  bool reassembly_running;
};

// One bit for each SDU of the reassembly window.
class DeliveredSdus {
 public:
  static constexpr uint64_t kSdus = 2048;  // UM_Window_Size with a 12 bit SN (7.2)

  GSTACK_RT void add(uint64_t count) noexcept { words_[word(count)] |= bit(count); }
  GSTACK_RT bool contains(uint64_t count) const noexcept {
    return (words_[word(count)] & bit(count)) != 0;
  }
  // The SDUs [from, to), kSdus at most.
  GSTACK_RT void remove(uint64_t from, uint64_t to) noexcept;
  // First SDU in [from, to) that is not here; to if there is none.
  GSTACK_RT uint64_t first_missing(uint64_t from, uint64_t to) const noexcept;

 private:
  static constexpr size_t word(uint64_t count) noexcept { return count % kSdus / 64; }
  static constexpr uint64_t bit(uint64_t count) noexcept { return uint64_t{1} << (count % 64); }

  std::array<uint64_t, kSdus / 64> words_{};
};

// Receiving UM entity (TS 38.322 V17.4.0 5.2.2.2).
//
// SDUs that came in segments are counted with 64 bits, and the low bits of the count are the SN:
// counts never wrap, so they compare without the modulus base of 7.1. Nothing comes a second time.
// So a segment for which there is no room pushes out the oldest SDU before its own, which
// t-Reassembly would give up next; if there is none, the segment is lost.
class UmRx {
 public:
  void open(const AssemblyPools& pools, const RlcConfig& config) noexcept;
  // Gives all buffers back and starts anew.
  GSTACK_RT void reset() noexcept;
  GSTACK_RT void reconfigure(const RlcConfig& config) noexcept { config_ = config; }

  // An SDU that the sink does not take is dropped.
  GSTACK_RT void on_pdu(const BufferView& pdu, const UmdHeader& header, SlotPoint slot,
                        const BearerId& bearer, IRlcSink& sink) noexcept;
  GSTACK_RT void tick(SlotPoint slot) noexcept;

  // Whether time has anything to do here: false until the next PDU.
  GSTACK_RT bool is_busy() const noexcept { return reassembly_.running(); }

  UmRxState state() const noexcept;

 private:
  static constexpr size_t kMaxHeld = 64;
  static constexpr uint64_t kFirst = 1U << 12;  // SN 0, with room for a window before it

  struct Held {  // an SDU of which only a part is here
    uint64_t count;
    uint32_t assembly;
    uint32_t block_bytes;  // what its block holds
  };

  uint32_t sn_mask() const noexcept { return (1U << config_.sn_bits) - 1; }
  uint64_t window() const noexcept { return uint64_t{1} << (config_.sn_bits - 1); }

  // The SDU has all its bytes now if that is the result; it stays until give_up_before() or drop().
  SduAssembly::Result store(uint64_t count, std::span<const uint8_t> data,
                            const UmdHeader& header) noexcept;
  Held* find_held(uint64_t count) noexcept;
  void drop(Held* held) noexcept;
  // false: no SDU before count has a block that is right for so many bytes.
  bool push_out_oldest(uint64_t count, uint32_t bytes) noexcept;
  // RX_Next_Reassembly becomes the first SDU from count on that was not delivered.
  void give_up_before(uint64_t count) noexcept;
  bool is_something_missing() const noexcept;
  void start_reassembly(SlotPoint slot) noexcept;

  AssemblyPools pools_{};
  RlcConfig config_{};

  uint64_t rx_next_reassembly_ = kFirst, rx_next_highest_ = kFirst, rx_timer_trigger_ = kFirst;
  SlotTimer reassembly_;

  // In ascending order, none before RX_Next_Reassembly
  StaticVector<Held, kMaxHeld> held_;
  DeliveredSdus delivered_;  // from RX_Next_Reassembly on
  uint64_t free_assemblies_ = ~uint64_t{0};
  std::array<SduAssembly, kMaxHeld> assemblies_;
};

}  // namespace gstack::ran::rlc
