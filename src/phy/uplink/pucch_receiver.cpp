#include "phy/uplink/pucch_receiver.h"

#include <algorithm>
#include <cmath>

#include "phy/polar/encoder_uci.h"
#include "phy/polar/short_block.h"

namespace gstack::phy {
namespace {

// Orthogonal sequences that exist for the DM-RS and the data of every hop, TS 38.211 V17.11.0
// Tables 6.3.2.4.1-1, 6.3.2.4.1-2 and 6.4.1.3.1.1-1: as many as the shortest of them is long.
size_t count_spreading_sequences(const PucchPdu& pdu) noexcept {
  return pdu.freq_hopping ? pdu.n_symbols / 4U : pdu.n_symbols / 2U;
}

bool is_valid_format2(const PucchPdu& pdu) noexcept {
  // Without CSI part 2: only formats 3 and 4 code it, TS 38.212 V17.13.0 6.3.1.1.3.
  const size_t n_bits = size_t{pdu.harq_bits} + pdu.sr_bits + pdu.csi1_bits;
  if (pdu.n_symbols > 2 || pdu.n_rb == 0 || pdu.n_rb > detail::kMaxFormat2Rbs || n_bits < 3 ||
      n_bits > 8 * kMaxUciBytes || pdu.csi2_bits != 0 || pdu.data_scrambling_id > 1023) {
    return false;
  }
  const size_t e = size_t{16} * pdu.n_symbols * pdu.n_rb;  // TS 38.212 V17.13.0 Table 6.3.1.4-1
  if (n_bits < kMinPolarUciBits) {
    return true;
  }
  // TS 38.212 V17.13.0 5.3.1: up to 25 bits with CRC there are three parity bits.
  const size_t k = uci_polar_layout(n_bits, e).k;
  return (k <= 25 ? k + 3 : k) <= e;
}

// Both of format 1, and in the same resource blocks and symbols.
bool collide_in_format1(const PucchPdu& a, const detail::PucchLayout& x, const PucchPdu& b,
                        const detail::PucchLayout& y) noexcept {
  return a.format == 1 && b.format == 1 && a.start_symbol == b.start_symbol &&
         a.n_symbols == b.n_symbols && x.first_rb == y.first_rb;
}

}  // namespace

bool is_valid(const PucchPdu& pdu, uint16_t offset_to_carrier, size_t carrier_n_rb) noexcept {
  const size_t bwp_end = size_t{pdu.bwp_start_crb} + pdu.bwp_size;
  if (pdu.bwp_start_crb < offset_to_carrier || bwp_end > offset_to_carrier + carrier_n_rb ||
      size_t{pdu.start_prb} + pdu.n_rb > pdu.bwp_size ||
      (pdu.freq_hopping && pdu.n_symbols > 1 &&
       size_t{pdu.second_hop_prb} + pdu.n_rb > pdu.bwp_size) ||
      pdu.n_symbols == 0 || size_t{pdu.start_symbol} + pdu.n_symbols > kSymbolsPerSlot) {
    return false;
  }
  if (pdu.format == 2) {
    return is_valid_format2(pdu);
  }
  if (pdu.format > 2 || pdu.n_rb != 1 || pdu.group_hopping > kGroupHoppingDisable ||
      pdu.hopping_id > 1023 || pdu.initial_cyclic_shift > 11 || pdu.sr_bits > 1 ||
      pdu.harq_bits > 2 || pdu.csi1_bits != 0 || pdu.csi2_bits != 0) {
    return false;
  }
  if (pdu.format == 0) {
    return pdu.n_symbols <= 2 && pdu.harq_bits + pdu.sr_bits > 0;
  }
  // Format 1 has no room for an SR beside HARQ-ACK: the choice of the resource tells it (phy.md
  // 3.4).
  return pdu.n_symbols >= 4 && pdu.occ_index < count_spreading_sequences(pdu) &&
         (pdu.sr_bits == 0) != (pdu.harq_bits == 0);
}

UciEntry not_processed(const PucchPdu& pdu) noexcept {
  UciEntry entry{};
  entry.handle = pdu.handle;
  entry.rnti = pdu.rnti;
  entry.source = pdu.format == 0   ? UciEntry::Source::PucchF0
                 : pdu.format == 1 ? UciEntry::Source::PucchF1
                                   : UciEntry::Source::PucchF2;
  uint16_t offset = 0;
  const auto part = [&](uint16_t n_bits) noexcept {
    const UciPart value{.bit_offset = offset,
                        .n_bits = n_bits,
                        .crc = CrcStatus::NotPresent,
                        .detection = {.state = DetState::NotProcessed, .margin_db = 0}};
    offset = static_cast<uint16_t>(offset + n_bits);
    return value;
  };
  // TS 38.212 V17.13.0 6.3.1.1.3.
  entry.harq = part(pdu.harq_bits);
  entry.sr = part(pdu.sr_bits);
  entry.csi1 = part(pdu.csi1_bits);
  entry.csi2 = part(pdu.csi2_bits);
  return entry;
}

void PucchReceiver::start(const ResourceGrid& grid, uint16_t offset_to_carrier, SlotPoint slot,
                          std::span<const PucchPdu> pdus) noexcept {
  GSTACK_ASSERT(pdus.size() <= kMaxPucch && grid.n_antennas() <= detail::kMaxPucchRx);
  grid_ = &grid;
  pdus_ = pdus;
  valid_ = 0;
  for (size_t i = 0; i < pdus.size(); ++i) {
    const PucchPdu& pdu = pdus[i];
    if (!phy::is_valid(pdu, offset_to_carrier, grid.n_rb())) {
      continue;
    }
    // A single symbol has nothing to hop to.
    const bool hopping = pdu.freq_hopping && pdu.n_symbols > 1;
    detail::PucchLayout& layout = layouts_[i];
    layout.slot = slot.slot;
    layout.n_hops = hopping ? 2 : 1;
    layout.n_symbols = pdu.n_symbols;
    layout.first_crb = {
        static_cast<uint16_t>(pdu.bwp_start_crb + pdu.start_prb),
        static_cast<uint16_t>(pdu.bwp_start_crb + (hopping ? pdu.second_hop_prb : pdu.start_prb))};
    for (size_t hop = 0; hop < 2; ++hop) {
      layout.first_rb[hop] = static_cast<uint16_t>(layout.first_crb[hop] - offset_to_carrier);
    }
    bool is_free = true;
    for (size_t j = 0; j < i; ++j) {
      is_free = is_free && !(is_valid(j) && collide_in_format1(pdu, layout, pdus[j], layouts_[j]));
    }
    valid_ |= is_free ? 1U << i : 0U;
  }
  sequences_.start(grid, pdus, layouts_, valid_);
}

UciEntry PucchReceiver::receive(size_t i) noexcept {
  GSTACK_ASSERT(i < pdus_.size());
  const PucchPdu& pdu = pdus_[i];
  UciEntry entry = not_processed(pdu);
  if (!is_valid(i)) {
    return entry;
  }
  const detail::PucchResult result =
      pdu.format == 2 ? format2_.receive(*grid_, pdu, layouts_[i], entry.payload.data())
                      : sequences_.receive(i, entry.payload.data());
  for (UciPart* const part : {&entry.harq, &entry.sr, &entry.csi1}) {
    if (part->n_bits != 0) {
      part->crc = result.crc;
      part->detection = {.state = result.state, .margin_db = result.margin_db};
    }
  }
  entry.sinr_db = result.sinr_db;
  entry.rssi_dbfs = result.rssi_dbfs;
  entry.timing_offset_ns = static_cast<int32_t>(std::lrint(result.timing_offset_ns));
  return entry;
}

}  // namespace gstack::phy
