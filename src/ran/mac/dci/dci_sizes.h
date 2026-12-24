#pragma once

#include <cstdint>
#include <optional>

#include "common/result.h"
#include "common/rt/rt_path.h"
#include "ran/api/config.h"
#include "ran/api/ue_config.h"

// Sizes of the DCI formats and of their fields (ran-protocols.md 2.4). ran-slot computes them once
// for the cell and once for every configuration of a UE; packing only reads them.
//
// TS 38.212 V17.13.0 7.3.1 makes the widths depend on RRC parameters. Those that the gNB varies are
// in CellConfig and UeL2Config. All others keep one value, which RRC must not change:
//   - one BWP, the initial one, as wide as the carrier; no supplementary uplink, one serving cell
//   - PDSCH and PUSCH: resourceAllocationType1, no CBG, no PT-RS; DMRS with maxLength len1 and only
//     for mapping type A, because with both types the wider antenna ports field counts
//   - PDSCH: one codeword, no vrb-ToPRB-Interleaver, no dynamicBundling, no rateMatchPatternGroup,
//     no aperiodic ZP CSI-RS, no tci-PresentInDCI, pdsch-HARQ-ACK-Codebook dynamic
//   - PUSCH: txConfig codebook with one SRS resource of one port, no transform precoding, no
//     frequencyHopping, betaOffsets semiStatic, reportTriggerSize absent or 0
//   - none of the parameters by which Releases 16 and 17 add or widen fields: priorityIndicatorDCI,
//     minimumSchedulingOffsetK0 and K2, harq-ProcessNumberSizeDCI, the time domain allocation lists
//     ForMultiPDSCH and ForMultiPUSCH, and all others that 7.3.1.1.2 and 7.3.1.2.2 name
// tests/ran/dci_rrc reads this back from the messages that rrc/codec encodes.
// RRC encodes txConfig and the SRS resource only if UeL2Config::srs.enabled. Without it 0_1 has a
// size here, but the UE must not be scheduled with it (TS 38.214 V17.16.0 6.1.1).
namespace gstack::ran {

// Contiguous RBs. In a DCI 1_0 of a common search space start counts from the first RB of
// CORESET 0, otherwise from the first RB of the BWP.
struct RbRange {
  uint16_t start, n_rb;
  friend constexpr bool operator==(const RbRange&, const RbRange&) = default;
};

// Frequency domain resource assignment of type 1: the resource indication value (RIV) of
// TS 38.214 V17.16.0 5.1.2.2.2 and 6.1.2.2.2.
struct FreqField {
  uint16_t n_units;      // N of the RIV
  uint8_t rbs_per_unit;  // K, not 1 only if a DCI 1_0 of the size for CORESET 0 serves a wider BWP
  uint8_t bits;
};

// nullopt: the field cannot express the range. It is outside of the BWP, not a multiple of K, or
// its RIV needs one of the bits that the size alignment has cut off.
[[nodiscard]] GSTACK_RT std::optional<uint32_t> to_riv(const FreqField& field,
                                                       RbRange range) noexcept;
// nullopt: not a valid RIV.
[[nodiscard]] GSTACK_RT std::optional<RbRange> from_riv(const FreqField& field,
                                                        uint32_t riv) noexcept;

// DCI 0_0 and 1_0 in one kind of search space; the alignment gives both the same size.
struct FallbackDci {
  uint16_t payload_bits;
  FreqField dl, ul;  // 1_0, 0_0
};
struct Dci01Layout {
  uint16_t payload_bits;
  FreqField freq;
  uint8_t time_alloc_bits, antenna_ports_bits;
};
struct Dci11Layout {
  uint16_t payload_bits;
  FreqField freq;
  uint8_t time_alloc_bits, harq_timing_bits, antenna_ports_bits;
};
// NOLINTNEXTLINE(cppcoreguidelines-pro-type-member-init): dci_sizes() fills in all of it.
struct DciSizes {
  FallbackDci css;
  std::optional<FallbackDci>
      uss;  // only if the UE monitors 0_0 and 1_0 in a search space of its own
  Dci01Layout dci_0_1;
  Dci11Layout dci_1_1;
};

// Fallback DCIs of the common search spaces, for every RNTI. They do not depend on the UE, so they
// reach it also while its configuration changes. invalid_argument: a bandwidth is not 1-275 RBs.
[[nodiscard]] GSTACK_RT Result<FallbackDci> css_fallback_dci(const CellConfig& cell) noexcept;

// All formats of a UE after the alignment of TS 38.212 V17.13.0 7.3.1.0: at most 3 sizes.
// fallback_in_uss: the UE monitors formats0-0-And-1-0 in a UE-specific search space as well, which
// the gNB does not configure today (2.4). invalid_argument: as above, a list of time allocations or
// K1 values is empty, or a dmrs_type is not 1 or 2.
[[nodiscard]] GSTACK_RT Result<DciSizes> dci_sizes(const CellConfig& cell, const UeL2Config& ue,
                                                   bool fallback_in_uss = false) noexcept;

}  // namespace gstack::ran
