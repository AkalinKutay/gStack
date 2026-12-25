#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "common/buffer/buffer_ptr.h"
#include "common/rt/rt_path.h"
#include "common/time/slot_point.h"
#include "common/types.h"
#include "ran/api/interfaces.h"
#include "ran/api/types.h"
#include "ran/api/ue_config.h"
#include "ran/rlc/sdu_assembly.h"
#include "ran/rlc/tx_sdu_pool.h"
#include "ran/rlc/um_rx.h"
#include "ran/rlc/um_tx.h"

namespace gstack::ran::rlc {

// What the factory lends to an entity.
struct UmMemory {
  TxSduPool* sdus;
  AssemblyPools assembly;
};

// UM RLC entity in both directions, TS 38.322 V17.4.0 4.2.1.2 (um-Bi-Directional, ran-protocols.md
// 6.8.2). The test UE uses the same class.
class alignas(kCacheLine) UmEntity final : public IRlcEntity {
 public:
  GSTACK_RT void open(const UmMemory& memory, const BearerId& bearer, const RlcConfig& config,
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

  uint32_t tx_next() const noexcept { return tx_.tx_next(); }
  UmRxState rx_state() const noexcept { return rx_.state(); }

 private:
  void start() noexcept;  // with nothing to do and nothing to report
  void report_delivered() noexcept;

  // As in AmEntity: an idle bearer answers from this cache line.
  IRlcSink* sink_ = nullptr;
  TxSduPool* sdus_ = nullptr;
  bool is_busy_ = false;       // false: neither time nor MAC has anything to do here
  bool is_fill_known_ = true;  // to ran-up, since the last push_sdu()
  uint32_t reported_fill_ = 0;
  BearerId bearer_{};

  UmTx tx_;
  RlcConfig config_{};
  UmRx rx_;
};

}  // namespace gstack::ran::rlc
