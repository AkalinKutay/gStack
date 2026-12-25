#include "phy/processor/ul_front_end.h"

#include <algorithm>
#include <cstddef>

namespace gstack::phy {
namespace {

// Whether a PUSCH before this one has the same HARQ process: only the first one gets it.
bool is_taken(const UlTtiRequest& request, size_t pusch) noexcept {
  const PuschPdu& pdu = request.pusch[pusch];
  return std::any_of(request.pusch.begin(), request.pusch.begin() + pusch,
                     [&](const PuschPdu& other) noexcept {
                       return other.rnti == pdu.rnti && other.harq_id == pdu.harq_id;
                     });
}

}  // namespace

UlFrontEnd::UlFrontEnd(const L1Options& limits, HarqBuffer& harq, UlIndications& indications)
    : harq_(harq), indications_(indications), pusch_(limits.max_n_rx, limits.max_carrier_n_rb) {
  receptions_.reserve(kMaxPusch);
  for (size_t i = 0; i < kMaxPusch; ++i) {
    receptions_.emplace_back(limits.max_carrier_n_rb);
  }
}

const FoundPuschs& UlFrontEnd::receive(const UlTtiRequest& request,
                                       const ResourceGrid& grid) noexcept {
  receive_pucch(request, grid);
  found_.clear();
  for (size_t i = 0; i < request.pusch.size(); ++i) {
    const PuschPdu& pdu = request.pusch[i];
    PuschGrant& grant = grants_[i];
    const bool taken = is_taken(request, i);
    if (taken || !make_grant(request.slot, pdu, grant)) {
      if (!taken) {
        harq_.miss(pdu);
      }
      indications_.error(request.slot, ErrorCode::InvalidPdu, pdu);
      close(request.slot, pdu);
      continue;
    }
    PuschReception& reception = receptions_[i];
    pusch_.receive(grid, pdu, grant, reception);
    if (has_uci(pdu)) {
      indications_.uci(request.slot, reception.uci);
    }
    if (reception.crc.pusch.state == DetState::Present) {
      found_.push_back({.granted = {.pdu = &pdu, .grant = &grant},
                        .ul_sch = reception.ul_sch(),
                        .crc = reception.crc});
    } else {
      harq_.miss(pdu);
      indications_.crc(request.slot, reception.crc);
    }
  }
  return found_;
}

void UlFrontEnd::close(const UlTtiRequest& request) noexcept {
  for (const PucchPdu& pdu : request.pucch) {
    indications_.uci(request.slot, not_processed(pdu));
  }
  for (const PuschPdu& pdu : request.pusch) {
    harq_.miss(pdu);
    close(request.slot, pdu);
  }
}

std::span<const GrantedPusch> UlFrontEnd::examine(const UlTtiRequest& request) noexcept {
  coming_.clear();
  for (size_t i = 0; i < request.pusch.size(); ++i) {
    if (!is_taken(request, i) && make_grant(request.slot, request.pusch[i], coming_grants_[i])) {
      coming_.push_back({.pdu = &request.pusch[i], .grant = &coming_grants_[i]});
    }
  }
  return {coming_.data(), coming_.size()};
}

// The other symbols of the slot are not in the grid.
bool UlFrontEnd::is_uplink(SlotPoint slot, uint8_t first_symbol, uint8_t n_symbols) const noexcept {
  return (symbol_range(first_symbol, n_symbols) & ~uint32_t{cell_->symbols.ul[slot.slot]}) == 0;
}

bool UlFrontEnd::make_grant(SlotPoint slot, const PuschPdu& pdu, PuschGrant& grant) const noexcept {
  const ConfigRequest& config = cell_->config;
  const PuschCell cell{.offset_to_carrier = config.offset_to_carrier,
                       .carrier_n_rb = config.carrier_n_rb,
                       .dmrs_type_a_position = config.dmrs_type_a_position,
                       .ul_harq_processes = config.ul_harq_processes};
  return is_uplink(slot, pdu.start_symbol, pdu.n_symbols) &&
         make_pusch_grant(cell, slot.slot, pdu, grant) && harq_.accepts(pdu, grant);
}

void UlFrontEnd::receive_pucch(const UlTtiRequest& request, const ResourceGrid& grid) noexcept {
  const std::span<const PucchPdu> pdus(request.pucch.data(), request.pucch.size());
  pucch_.start(grid, cell_->config.offset_to_carrier, request.slot, pdus);
  for (size_t i = 0; i < pdus.size(); ++i) {
    const PucchPdu& pdu = pdus[i];
    if (pucch_.is_valid(i) && is_uplink(request.slot, pdu.start_symbol, pdu.n_symbols)) {
      indications_.uci(request.slot, pucch_.receive(i));
    } else {
      indications_.error(request.slot, ErrorCode::InvalidPdu, pdu);
      indications_.uci(request.slot, not_processed(pdu));
    }
  }
}

void UlFrontEnd::close(SlotPoint slot, const PuschPdu& pdu) noexcept {
  if (has_uci(pdu)) {
    indications_.uci(slot, uci_not_processed(pdu));
  }
  indications_.crc(slot, crc_not_processed(pdu));
}

}  // namespace gstack::phy
