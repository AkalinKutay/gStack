#include "ran/rlc/um_tx.h"

#include <cstring>

#include "common/types.h"
#include "ran/rlc/um_pdu.h"

namespace gstack::ran::rlc {

void UmTx::open(TxSduPool& pool, const RlcConfig& config) noexcept {
  pool_ = &pool;
  config_ = config;
  reset();
}

void UmTx::reset() noexcept {
  if (first_ != kNoSdu) {
    pool_->put(first_, last_);
  }
  tx_next_ = 0;
  first_ = last_ = kNoSdu;
  sent_ = bytes_ = n_sdus_ = 0;
  delivered_.reset();
}

void UmTx::push(const RlcSdu& sdu) noexcept {
  GSTACK_ASSERT(sdu.sdu.block != nullptr && sdu.sdu.len > 0 && sdu.sdu.len <= 0xFFFF);
  const TxSduIndex index = pool_->take(sdu);
  if (first_ == kNoSdu) {
    first_ = index;
  } else {
    (*pool_)[last_].next = index;
  }
  last_ = index;
  bytes_ += sdu.sdu.len;
  ++n_sdus_;
}

uint32_t UmTx::pending_bytes() const noexcept {
  constexpr uint32_t kWhole = umd_header_bytes(6, true, true);
  const uint32_t bytes = bytes_ + n_sdus_ * kWhole;
  return sent_ == 0 ? bytes : bytes + umd_header_bytes(config_.sn_bits, false, true) - kWhole;
}

std::optional<uint32_t> UmTx::head_arrival_us() const noexcept {
  return first_ == kNoSdu ? std::nullopt : std::optional{(*pool_)[first_].arrival_us};
}

size_t UmTx::pull(std::span<uint8_t> out) noexcept {
  if (first_ == kNoSdu) {
    return 0;
  }
  const TxSdu& sdu = (*pool_)[first_];
  const std::span<const uint8_t> left = sdu.sdu.bytes().subspan(sent_);
  const bool first = sent_ == 0;
  const bool last = out.size() >= umd_header_bytes(config_.sn_bits, first, true) + left.size();
  const uint32_t header = umd_header_bytes(config_.sn_bits, first, last);
  if (out.size() <= header) {
    return 0;
  }
  const size_t len = last ? left.size() : out.size() - header;
  write_umd_header(out, config_.sn_bits,
                   {.sn = tx_next_,
                    .first = first,
                    .last = last,
                    .so = static_cast<uint16_t>(sent_),
                    .size_bytes = 0});
  std::memcpy(out.data() + header, left.data(), len);

  sent_ += static_cast<uint32_t>(len);
  bytes_ -= static_cast<uint32_t>(len);
  if (last) {
    if (!first) {
      tx_next_ = (tx_next_ + 1) & ((1U << config_.sn_bits) - 1);
    }
    delivered_ = sdu.pdcp_sn;
    const TxSduIndex next = sdu.next;
    pool_->put(first_, first_);
    first_ = next;
    sent_ = 0;
    --n_sdus_;
  }
  return header + len;
}

uint32_t UmTx::discard_expired(uint32_t now_us) noexcept {
  if (config_.discard_ms == kInf16 || first_ == kNoSdu) {
    return 0;
  }
  const int32_t limit_us = int32_t{config_.discard_ms} * 1000;
  // ran-up writes the arrival after ran-slot has read the time of this slot, perhaps: an SDU can be
  // younger than now.
  const auto is_expired = [&](TxSduIndex index) {
    return static_cast<int32_t>(now_us - (*pool_)[index].arrival_us) > limit_us;
  };
  const TxSduIndex begun = sent_ != 0 ? first_ : kNoSdu;
  const TxSduIndex oldest = begun != kNoSdu ? (*pool_)[begun].next : first_;
  TxSduIndex behind = oldest, newest = kNoSdu;
  uint32_t n = 0;
  for (; behind != kNoSdu && is_expired(behind); behind = (*pool_)[behind].next) {
    bytes_ -= static_cast<uint32_t>((*pool_)[behind].sdu.bytes().size());
    newest = behind;
    ++n;
  }
  if (n == 0) {
    return 0;
  }
  const uint32_t pdcp_sn = (*pool_)[newest].pdcp_sn;
  pool_->put(oldest, newest);
  n_sdus_ -= n;
  if (begun != kNoSdu) {
    // Reports name the end of an unbroken run, so those behind it are done when it is.
    (*pool_)[begun].next = behind;
    (*pool_)[begun].pdcp_sn = pdcp_sn;
  } else {
    first_ = behind;
    delivered_ = pdcp_sn;
  }
  if (behind == kNoSdu) {
    last_ = begun;
  }
  return n;
}

}  // namespace gstack::ran::rlc
