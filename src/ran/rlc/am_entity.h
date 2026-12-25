#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "ran/api/interfaces.h"
#include "ran/rlc/am_rx.h"
#include "ran/rlc/am_tx.h"

namespace gstack::ran::rlc {

// What the factory lends to an entity.
struct AmMemory {
  TxSduPool* sdus;
  std::span<TxGroup> window;
  uint32_t window_sdus;
  AssemblyPools assembly;
  StatusBudget* status_budget;
};

// AM RLC entity, TS 38.322 V17.4.0 4.2.1.3. The test UE uses the same class.
class alignas(kCacheLine) AmEntity final : public IRlcEntity {
 public:
  // Half a transport block of STATUS PDUs would cost milliseconds. A peer needs one in a slot, and
  // some more when HARQ delivers several transport blocks at once. If one is ignored that matters,
  // our t-PollRetransmit goes on and asks for the report again.
  static constexpr uint32_t kMaxStatusPdusPerSlot = 8;

  GSTACK_RT void open(const AmMemory& memory, const BearerId& bearer, const RlcConfig& config,
                      IRlcSink& sink) noexcept;
  GSTACK_RT void close() noexcept;
  bool is_open() const noexcept { return sink_ != nullptr; }

  GSTACK_RT uint32_t pending_bytes(SlotPoint slot) const noexcept override;
  GSTACK_RT std::optional<uint32_t> head_arrival_us() const noexcept override;
  GSTACK_RT size_t pull_pdu(std::span<uint8_t> out, SlotPoint slot) noexcept override;
  GSTACK_RT void on_pdu(const BufferView& pdu, SlotPoint slot) noexcept override;
  GSTACK_RT void push_sdu(const RlcSdu& sdu) noexcept override;
  GSTACK_RT void tick(SlotPoint slot) noexcept override;
  GSTACK_RT uint32_t discard_expired(uint32_t now_us) noexcept override;
  GSTACK_RT void reconfigure(const RlcConfig& config) noexcept override;
  // The rights to the SDUs are dropped in the ticks that follow (TxSduPool).
  GSTACK_RT void reestablish(uint16_t epoch) noexcept override;

  AmTxState tx_state() const noexcept { return tx_.state(); }
  AmRxState rx_state() const noexcept { return rx_.state(); }

 private:
  void report_delivered() noexcept;

  // MAC asks every bearer of the cell in every slot. An idle one answers from this cache line.
  IRlcSink* sink_ = nullptr;
  TxSduPool* sdus_ = nullptr;
  bool is_busy_ = false;  // false: neither time nor MAC has anything to do here

  BearerId bearer_{};
  RlcConfig config_{};
  AmTx tx_;
  uint32_t reported_fill_ = 0;
  bool is_fill_known_ = true;  // to ran-up, since the last push_sdu()
  std::optional<SlotPoint> status_slot_;
  uint32_t n_status_pdus_ = 0;  // in status_slot_
  AmRx rx_;
};

}  // namespace gstack::ran::rlc
