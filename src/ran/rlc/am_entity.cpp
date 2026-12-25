#include "ran/rlc/am_entity.h"

#include "common/types.h"

namespace gstack::ran::rlc {

void AmEntity::open(const AmMemory& memory, const BearerId& bearer, const RlcConfig& config,
                    IRlcSink& sink) noexcept {
  GSTACK_ASSERT(config.mode == RlcConfig::Mode::Am &&
                (config.sn_bits == 12 || config.sn_bits == 18));
  sink_ = &sink;
  sdus_ = memory.sdus;
  bearer_ = bearer;
  config_ = config;
  is_busy_ = false;
  reported_fill_ = 0;
  is_fill_known_ = true;
  status_slot_.reset();
  tx_.open(*memory.sdus, memory.window, memory.window_sdus, config);
  rx_.open(memory.assembly, *memory.status_budget, config);
}

void AmEntity::close() noexcept {
  tx_.reset();
  rx_.reset();
  sink_ = nullptr;
}

uint32_t AmEntity::pending_bytes(SlotPoint slot) const noexcept {
  return is_busy_ ? rx_.status_bytes(slot) + tx_.pending_bytes() : 0;
}

std::optional<uint32_t> AmEntity::head_arrival_us() const noexcept { return tx_.head_arrival_us(); }

size_t AmEntity::pull_pdu(std::span<uint8_t> out, SlotPoint slot) noexcept {
  // Control PDUs first (5.2.3.1.1)
  const size_t status = rx_.pull_status(out, slot);
  return status != 0 ? status : tx_.pull(out, slot);
}

void AmEntity::on_pdu(const BufferView& pdu, SlotPoint slot) noexcept {
  const std::span<const uint8_t> bytes = pdu.bytes();
  if (bytes.empty()) {
    return;  // MAC passes on whatever length the subheader has
  }
  is_busy_ = true;
  if (is_data_pdu(bytes)) {
    if (const auto header = read_amd_header(bytes, config_.sn_bits)) {
      rx_.on_data_pdu(pdu, *header, slot, bearer_, *sink_);
    }
    return;
  }
  if (status_slot_ != slot) {
    status_slot_ = slot;
    n_status_pdus_ = 0;
  }
  if (n_status_pdus_ == kMaxStatusPdusPerSlot) {
    return;
  }
  ++n_status_pdus_;
  const bool max_retx = tx_.on_status_pdu(bytes);
  report_delivered();
  if (max_retx) {
    sink_->on_max_retx(bearer_);
  }
}

void AmEntity::push_sdu(const RlcSdu& sdu) noexcept {
  is_busy_ = true;
  is_fill_known_ = false;  // also if the SDU leaves before the next tick
  tx_.push(sdu);
}

void AmEntity::tick(SlotPoint slot) noexcept {
  using Type = RlcStatus::Type;
  sdus_->drop_some(slot);
  if (!is_busy_) {
    return;
  }
  rx_.tick(slot);
  const bool max_retx = tx_.tick(slot);
  report_delivered();
  if (const uint32_t fill = tx_.fill_bytes();
      (fill != reported_fill_ || !is_fill_known_) &&
      sink_->on_status({.type = Type::TxFill, .bearer = bearer_, .value = fill})) {
    reported_fill_ = fill;
    is_fill_known_ = true;
  }
  is_busy_ =
      rx_.is_busy() || tx_.is_busy() || tx_.fill_bytes() != reported_fill_ || !is_fill_known_;
  if (max_retx) {
    sink_->on_max_retx(bearer_);
  }
}

// If the ring is full, the next tick tries again.
void AmEntity::report_delivered() noexcept {
  const std::optional<uint32_t> pdcp_sn = tx_.delivered();
  if (pdcp_sn && sink_->on_status(
                     {.type = RlcStatus::Type::Delivered, .bearer = bearer_, .value = *pdcp_sn})) {
    tx_.delivered_reported();
  }
}

// The discardTimer of an AM bearer runs in PDCP, before an SDU gets its SN (4.2).
uint32_t AmEntity::discard_expired(uint32_t) noexcept { return 0; }

void AmEntity::reconfigure(const RlcConfig& config) noexcept {
  GSTACK_ASSERT(config.mode == config_.mode && config.sn_bits == config_.sn_bits);
  config_ = config;
  tx_.reconfigure(config);
  rx_.reconfigure(config);
}

void AmEntity::reestablish(uint16_t epoch) noexcept {
  report_delivered();  // still of the old epoch
  tx_.reset();
  rx_.reset();
  is_busy_ = false;
  reported_fill_ = 0;
  is_fill_known_ = true;
  bearer_.epoch = epoch;
}

}  // namespace gstack::ran::rlc
