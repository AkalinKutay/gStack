#pragma once

#include <cstdint>
#include <span>

#include "common/result.h"
#include "ran/api/config.h"
#include "ran/api/ngap.h"

// MIB, SIB1, SI and paging (ran-protocols.md 2.5, 6.1). The functions check only what the
// messages cannot express or the standard forbids; rrc/cell checks the cell.
namespace gstack::ran::rrc {

inline constexpr size_t kMaxSiOctets = 372;  // 2976 bits, TS 38.331 V17.18.0 5.2.1
inline constexpr size_t kMaxPagingRecords = 32;

// SI message 1: SIB2, for UEs that camp only on a cell with it. Off: SIB1 announces no SI message.
struct SiConfig {
  bool sib2 = false;
  uint16_t period_frames = 32, window_slots = 20;  // si-Periodicity, si-WindowLength
};

// The BCCH-BCH message, 24 bits, with the SFN field 0 (phy::SsbPdu.mib).
Result<uint32_t> encode_mib(const CellConfig& cell);
// BCCH-DL-SCH messages
Result<Bytes> encode_sib1(const CellConfig& cell, const SiConfig& si);
Result<Bytes> encode_si(const CellConfig& cell);
// PCCH message, one record for each UE; 1 to kMaxPagingRecords
Result<Bytes> encode_paging(std::span<const FiveGSTmsi> ues);

}  // namespace gstack::ran::rrc
