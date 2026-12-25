#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "common/rt/rt_path.h"
#include "ran/api/types.h"
#include "ran/api/ue_config.h"
#include "ran/rlc/tx_sdu_pool.h"

namespace gstack::ran::rlc {

// Transmitting UM entity (TS 38.322 V17.4.0 5.2.2.1, 5.4). An SDU is done with its last byte.
class UmTx {
 public:
  void open(TxSduPool& pool, const RlcConfig& config) noexcept;
  // Puts all SDUs down and starts anew.
  GSTACK_RT void reset() noexcept;
  GSTACK_RT void reconfigure(const RlcConfig& config) noexcept { config_ = config; }

  GSTACK_RT void push(const RlcSdu& sdu) noexcept;
  // Bytes with headers, if every SDU goes out in one more PDU.
  GSTACK_RT uint32_t pending_bytes() const noexcept;
  GSTACK_RT std::optional<uint32_t> head_arrival_us() const noexcept;
  GSTACK_RT uint32_t fill_bytes() const noexcept { return bytes_; }  // of SDUs, not sent yet
  GSTACK_RT size_t pull(std::span<uint8_t> out) noexcept;

  // Drops the SDUs that have waited for more than discard_ms and of which nothing was sent, and
  // returns their number.
  GSTACK_RT uint32_t discard_expired(uint32_t now_us) noexcept;

  // Whether there is anything to send or to report: false until the next push().
  GSTACK_RT bool is_busy() const noexcept { return first_ != kNoSdu || delivered_; }

  // PDCP SN of the last SDU that is done, sent or discarded, until it has been reported.
  GSTACK_RT std::optional<uint32_t> delivered() const noexcept { return delivered_; }
  GSTACK_RT void delivered_reported() noexcept { delivered_.reset(); }

  uint32_t tx_next() const noexcept { return tx_next_; }  // TX_Next (7.1)

 private:
  TxSduPool* pool_ = nullptr;
  RlcConfig config_{};
  uint32_t tx_next_ = 0;
  TxSduIndex first_ = kNoSdu, last_ = kNoSdu;  // the chain of the SDUs, in the order of push()
  uint32_t sent_ = 0;                          // bytes of the first one
  uint32_t bytes_ = 0, n_sdus_ = 0;            // not sent yet
  std::optional<uint32_t> delivered_;
};

}  // namespace gstack::ran::rlc
