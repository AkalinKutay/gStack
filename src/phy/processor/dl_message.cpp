#include "phy/processor/dl_message.h"

#include <algorithm>

#include "phy/processor/control_cell.h"

namespace gstack::phy {
namespace {

template <class T, size_t N>
bool is_valid_list(const StaticVector<T, N>& list) noexcept {
  return list.size() <= N;
}

bool are_valid_pdcchs(const StaticVector<PdcchPdu, kMaxPdcch>& pdus) noexcept {
  return is_valid_list(pdus) &&
         std::ranges::all_of(pdus, [](const PdcchPdu& pdu) { return is_valid_list(pdu.dci); });
}

uint16_t symbols_of(const StaticVector<PdcchPdu, kMaxPdcch>& pdus) noexcept {
  uint16_t symbols = 0;
  for (const PdcchPdu& pdu : pdus) {
    symbols |= symbol_range(pdu.start_symbol, pdu.n_symbols);
  }
  return symbols;
}

}  // namespace

bool DlMessage::take(PhyDlRing& ring) noexcept {
  release();
  if (!ring.try_pop(request_)) {
    return false;
  }
  // A list that claims to be too long is full of rights all the same.
  const auto& tbs = request_.tx_data.tbs;
  for (size_t i = 0; i < std::min(tbs.size(), tbs_.size()); ++i) {
    tbs_[i] = BufferPtr::adopt(tbs.data()[i].tb);
  }
  return true;
}

void DlMessage::release() noexcept {
  for (BufferPtr& tb : tbs_) {
    tb.reset();
  }
}

std::span<const uint8_t> DlMessage::tb(size_t i) const noexcept {
  const BufferPtr& tb = tbs_[i];
  const uint32_t length = request_.tx_data.tbs[i].tb.len;
  if (!tb || length > tb.block()->capacity || tb.offset() > tb.block()->capacity - length) {
    return {};
  }
  return tb.bytes();
}

bool has_valid_lists(const DlTtiRequest& request) noexcept {
  return is_valid_list(request.ssb) && are_valid_pdcchs(request.pdcch) &&
         is_valid_list(request.pdsch) && is_valid_list(request.csi_rs) &&
         std::ranges::all_of(request.pdsch,
                             [](const PdschPdu& pdu) { return is_valid_list(pdu.reserved); });
}

bool has_valid_lists(const UlDciRequest& request) noexcept {
  return are_valid_pdcchs(request.pdcch);
}

uint16_t requested_symbols(const DlTtiRequest& request) noexcept {
  uint16_t symbols = symbols_of(request.pdcch);
  for (const PdschPdu& pdu : request.pdsch) {
    symbols |= symbol_range(pdu.start_symbol, pdu.n_symbols);
  }
  for (const CsiRsPdu& pdu : request.csi_rs) {
    symbols |= symbol_range(pdu.l0, pdu.type == kCsiRsZeroPower ? 0 : 1);
  }
  return symbols;
}

uint16_t requested_symbols(const UlDciRequest& request) noexcept {
  return symbols_of(request.pdcch);
}

}  // namespace gstack::phy
