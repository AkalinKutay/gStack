#include "phy/processor/dl_slot_encoder.h"

#include <algorithm>

namespace gstack::phy {

DlSlotEncoder::DlSlotEncoder(const L1Options& limits, DlIndications& indications)
    : indications_(indications),
      clipped_(metrics::counter("tx_clipped")),
      modulator_(limits.max_fft_size,
                 limits.realtime ? FftPlanning::Measured : FftPlanning::Estimated),
      grid_(limits.max_n_tx, limits.max_carrier_n_rb) {}

void DlSlotEncoder::configure(const CellContext& cell) noexcept {
  cell_ = &cell;
  mib_ = cell.config.ssb.mib;
  grid_.resize(cell.config.n_tx, cell.config.carrier_n_rb);
}

uint16_t DlSlotEncoder::encode(SlotPoint slot, DlMessage* message,
                               std::span<cs16> samples) noexcept {
  const uint8_t ssb_blocks = cell_->ssb.blocks(slot);
  auto active =
      static_cast<uint16_t>(ssb_symbols(ssb_blocks) | periodic_csi_rs_symbols(cell_->config, slot));
  const DlTtiRequest* dl_tti = nullptr;
  const UlDciRequest* ul_dci = nullptr;
  if (message != nullptr && accepts(slot, message->request().dl_tti)) {
    dl_tti = &message->request().dl_tti;
    active |= requested_symbols(*dl_tti);
    if (accepts(slot, message->request().ul_dci)) {
      ul_dci = &message->request().ul_dci;
      active |= requested_symbols(*ul_dci);
    }
  }

  // Nothing is written outside of these symbols and none of the others is modulated.
  for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
    if ((active >> l & 1) != 0) {
      std::ranges::fill(grid_.symbol(0, l), cf32{});
    }
  }
  write_ssb(slot, ssb_blocks, dl_tti);
  cell_->csi_rs.write_periodic(slot, grid_);
  if (dl_tti != nullptr) {
    write_pdsch(slot, ssb_blocks, *message);
    write_pdcch(slot, MessageId::DlTti, dl_tti->pdcch);
    write_csi_rs(slot, dl_tti->csi_rs);
  }
  if (ul_dci != nullptr) {
    write_pdcch(slot, MessageId::UlDci, ul_dci->pdcch);
  }
  if (message != nullptr) {
    message->release();
  }

  const uint32_t clipped =
      modulator_.modulate_slot(cell_->tx, slot.slot, grid_, 0, active, samples);
  if (clipped != 0) {
    clipped_.add(clipped);
  }
  return active;
}

bool DlSlotEncoder::accepts(SlotPoint slot, const DlTtiRequest& request) noexcept {
  // A signal outside of the DL symbols cannot be sent: tx_active_mask has to contain it, but only
  // DL symbols (phy.md 6.2).
  if (!has_valid_lists(request) ||
      (requested_symbols(request) & ~cell_->symbols.dl[slot.slot]) != 0) {
    indications_.error(slot, MessageId::DlTti, ErrorCode::MsgSlotErr);
    return false;
  }
  return true;
}

bool DlSlotEncoder::accepts(SlotPoint slot, const UlDciRequest& request) noexcept {
  if (request.pdcch.empty()) {
    return false;  // no UL grants: L2 has not filled in this part
  }
  if (request.slot != slot) {
    indications_.error(slot, MessageId::UlDci, ErrorCode::InvalidSfn);
    return false;
  }
  if (!has_valid_lists(request) ||
      (requested_symbols(request) & ~cell_->symbols.dl[slot.slot]) != 0) {
    indications_.error(slot, MessageId::UlDci, ErrorCode::UlDciErr);
    return false;
  }
  return true;
}

void DlSlotEncoder::write_ssb(SlotPoint slot, uint8_t blocks,
                              const DlTtiRequest* request) noexcept {
  if (request != nullptr && !request->ssb.empty()) {
    const SsbPdu& pdu = request->ssb[0];
    if (pdu.block_index < kMaxSsb && (blocks >> pdu.block_index & 1) != 0 &&
        cell_->ssb.accepts(pdu.mib)) {
      mib_ = pdu.mib;
    } else {
      report_invalid(slot, MessageId::DlTti, PduType::Ssb, 0, 0);
    }
  } else if (request != nullptr && blocks != 0) {
    indications_.error(slot, MessageId::DlTti, ErrorCode::BchMissing);
  }
  if (blocks != 0) {
    cell_->ssb.encode(slot, mib_, grid_);
  }
}

void DlSlotEncoder::write_pdsch(SlotPoint slot, uint8_t ssb_blocks,
                                const DlMessage& message) noexcept {
  const auto& pdus = message.request().dl_tti.pdsch;
  const TxDataRequest& data = message.request().tx_data;
  if (pdus.empty() && data.tbs.empty()) {
    return;  // without a PDSCH, L2 has not filled in the data
  }
  // Without its data, no PDSCH is sent.
  if (data.slot != slot) {
    indications_.error(slot, MessageId::TxData, ErrorCode::InvalidSfn);
    return;
  }
  if (!has_valid_lists(data)) {
    indications_.error(slot, MessageId::TxData, ErrorCode::TxErr);
    return;
  }
  uint32_t used = 0;  // bit i: tbs[i]
  bool is_complete = true;
  for (const PdschPdu& pdu : pdus) {
    const TxTb* const entry = std::ranges::find(data.tbs, pdu.pdu_index, &TxTb::pdu_index);
    const auto i = static_cast<size_t>(entry - data.tbs.begin());
    if (i == data.tbs.size() || (used >> i & 1) != 0) {
      is_complete = false;
      continue;
    }
    used |= 1U << i;
    const std::span<const uint8_t> tb = message.tb(i);
    if (tb.empty() || tb.size() != pdu.tb_size_bytes) {
      is_complete = false;
      continue;
    }
    if (!cell_->pdsch.encode(slot, pdu, tb, ssb_blocks, grid_)) {
      report_invalid(slot, MessageId::DlTti, PduType::Pdsch, pdu.rnti, pdu.pdu_index);
    }
  }
  if (!is_complete || used != (1U << data.tbs.size()) - 1) {
    indications_.error(slot, MessageId::TxData, ErrorCode::TxErr);
  }
}

void DlSlotEncoder::write_pdcch(SlotPoint slot, MessageId message,
                                std::span<const PdcchPdu> pdus) noexcept {
  for (size_t i = 0; i < pdus.size(); ++i) {
    const uint32_t invalid = cell_->pdcch.encode(slot, pdus[i], grid_);
    for (size_t j = 0; invalid >> j != 0; ++j) {
      if ((invalid >> j & 1) != 0) {
        report_invalid(slot, message, PduType::Pdcch, pdus[i].dci[j].rnti, 256 * i + j);
      }
    }
  }
}

void DlSlotEncoder::write_csi_rs(SlotPoint slot, std::span<const CsiRsPdu> pdus) noexcept {
  for (size_t i = 0; i < pdus.size(); ++i) {
    if (!cell_->csi_rs.write(slot, pdus[i], grid_)) {
      report_invalid(slot, MessageId::DlTti, PduType::CsiRs, 0, i);
    }
  }
}

void DlSlotEncoder::report_invalid(SlotPoint slot, MessageId message, PduType type, uint16_t rnti,
                                   size_t pdu) noexcept {
  indications_.error(slot, {.message = message,
                            .code = ErrorCode::InvalidPdu,
                            .pdu_type = type,
                            .rnti = rnti,
                            .pdu = static_cast<uint32_t>(pdu)});
}

}  // namespace gstack::phy
