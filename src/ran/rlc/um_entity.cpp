#include "ran/rlc/um_entity.h"

namespace gstack::ran::rlc {

void UmEntity::open(const UmMemory& memory, const BearerId& bearer, const RlcConfig& config,
                    IRlcSink& sink) noexcept {
  GSTACK_ASSERT(config.mode == RlcConfig::Mode::Um &&
                (config.sn_bits == 6 || config.sn_bits == 12));
  sink_ = &sink;
  sdus_ = memory.sdus;
  bearer_ = bearer;
  config_ = config;
  tx_.open(*memory.sdus, config);
  rx_.open(memory.assembly, config);
  start();
}

void UmEntity::close() noexcept {
  tx_.reset();
  rx_.reset();
  sink_ = nullptr;
}

void UmEntity::start() noexcept {
  is_busy_ = false;
  reported_fill_ = 0;
  is_fill_known_ = true;
}

uint32_t UmEntity::pending_bytes(SlotPoint) const noexcept {
  return is_busy_ ? tx_.pending_bytes() : 0;
}

std::optional<uint32_t> UmEntity::head_arrival_us() const noexcept { return tx_.head_arrival_us(); }

size_t UmEntity::pull_pdu(std::span<uint8_t> out, SlotPoint) noexcept { return tx_.pull(out); }

void UmEntity::on_pdu(const BufferView& pdu, SlotPoint slot) noexcept {
  if (const auto header = read_umd_header(pdu.bytes(), config_.sn_bits)) {
    is_busy_ = true;
    rx_.on_pdu(pdu, *header, slot, bearer_, *sink_);
  }
}

void UmEntity::push_sdu(const RlcSdu& sdu) noexcept {
  is_busy_ = true;
  is_fill_known_ = false;  // also if the SDU leaves before the next tick
  tx_.push(sdu);
}

void UmEntity::tick(SlotPoint slot) noexcept {
  using Type = RlcStatus::Type;
  sdus_->drop_some(slot);
  if (!is_busy_) {
    return;
  }
  rx_.tick(slot);
  report_delivered();
  if (const uint32_t fill = tx_.fill_bytes();
      (fill != reported_fill_ || !is_fill_known_) &&
      sink_->on_status({.type = Type::TxFill, .bearer = bearer_, .value = fill})) {
    reported_fill_ = fill;
    is_fill_known_ = true;
  }
  is_busy_ =
      rx_.is_busy() || tx_.is_busy() || tx_.fill_bytes() != reported_fill_ || !is_fill_known_;
}

// "Delivered" means sent or discarded here (ran-protocols.md 3.4). If the ring is full, the next
// tick tries again.
void UmEntity::report_delivered() noexcept {
  const std::optional<uint32_t> pdcp_sn = tx_.delivered();
  if (pdcp_sn && sink_->on_status(
                     {.type = RlcStatus::Type::Delivered, .bearer = bearer_, .value = *pdcp_sn})) {
    tx_.delivered_reported();
  }
}

uint32_t UmEntity::discard_expired(uint32_t now_us) noexcept {
  const uint32_t n = is_busy_ ? tx_.discard_expired(now_us) : 0;
  if (n != 0) {
    report_delivered();
  }
  return n;
}

void UmEntity::reconfigure(const RlcConfig& config) noexcept {
  GSTACK_ASSERT(config.mode == config_.mode && config.sn_bits == config_.sn_bits);
  config_ = config;
  tx_.reconfigure(config);
  rx_.reconfigure(config);
}

void UmEntity::reestablish(uint16_t epoch) noexcept {
  report_delivered();  // still of the old epoch
  tx_.reset();
  rx_.reset();
  start();
  bearer_.epoch = epoch;
}

}  // namespace gstack::ran::rlc
