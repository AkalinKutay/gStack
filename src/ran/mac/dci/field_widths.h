#pragma once

#include <cstdint>

// Widths of the DCI fields that do not depend on the configuration, TS 38.212 V17.13.0 7.3.1.1 and
// 7.3.1.2. For the RRC parameters behind some of them see dci_sizes.h.
namespace gstack::ran::field_widths {

inline constexpr uint8_t kIdentifier = 1, kHoppingFlag = 1, kVrbMapping = 1, kMcs = 5, kNdi = 1,
                         kRv = 2, kHarqId = 4, kDai = 2, kTpc = 2, kPucchResource = 3,
                         kSrsRequest = 2, kDmrsInit = 1, kUlSchIndicator = 1;
// The fallback formats have a fixed width where 0_1 and 1_1 follow the length of a list.
inline constexpr uint8_t kFallbackTimeAlloc = 4, kFallbackHarqTiming = 3;
// 1_0 with SI-RNTI, RA-RNTI, P-RNTI
inline constexpr uint8_t kSystemInfoIndicator = 1, kTbScaling = 2, kShortMessageIndicator = 2,
                         kShortMessage = 8;
inline constexpr uint8_t kReservedSi = 15, kReservedRa = 16, kReservedPaging = 6;
// 1_0 as a PDCCH order
inline constexpr uint8_t kPreambleIndex = 6, kUlSulIndicator = 1, kSsbIndex = 6,
                         kPrachMaskIndex = 4, kReservedOrder = 10;

}  // namespace gstack::ran::field_widths
