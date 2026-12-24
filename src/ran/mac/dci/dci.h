#pragma once

#include <cstdint>
#include <optional>

#include "common/rt/rt_path.h"
#include "phy/api/messages.h"
#include "ran/mac/dci/dci_sizes.h"

// DCI formats 0_0, 0_1, 1_0 and 1_1, TS 38.212 V17.13.0 7.3.1.1 and 7.3.1.2, for the RRC
// configuration of dci_sizes.h.
//
// The structures hold what the scheduler decides; fields that are constant or reserved in this
// configuration are not in them. Unless a remark says otherwise a member is the value of the field:
//   time_alloc      place in the list of time domain allocations, from 0; which list see below
//   tpc             TS 38.213 V17.14.0 Tables 7.1.1-1 (PUSCH) and 7.2.1-1 (PUCCH)
//   dai             DAI - 1, TS 38.213 V17.14.0 Tables 9.1.3-1 and 9.1.3-2
//   pucch_resource  PUCCH resource indicator
//   harq_timing     place in dl-DataToUL-ACK; in 1_0 K1 - 1, TS 38.213 V17.14.0 9.2.3
//   antenna_ports   TS 38.212 V17.13.0 Tables 7.3.1.1.2-8 and -16, 7.3.1.2.2-1 and -3
//
// The search space decides on the list behind time_alloc, TS 38.214 V17.16.0 Tables 5.1.2.1.1-1,
// 6.1.2.1.1-1 and 6.1.2.1.1-1A:
//   SI-RNTI in the Type0-PDCCH common search space, SIB1: default table A, 0 is its row 1
//   any other common search space of CORESET 0, also with C-RNTI: the lists of SIB1,
//     CellConfig::pdsch_alloc for 1_0 and CellConfig::pusch_alloc for 0_0
//   a UE-specific search space: UeL2Config::pdsch.alloc for 1_1, UeL2Config::pusch.alloc for 0_1
//
// pack_*() returns nullopt if a value does not fit into its field, unpack_*() if the payload has
// another size or format, or an invalid RIV.
namespace gstack::ran {

struct DciPayload {
  uint16_t n_bits;
  decltype(phy::DciPdu::payload) bits;  // bit string; zeros after n_bits
};

// --- UL --------------------------------------------------------------------------------------

// The PUSCH does not hop, so the frequency hopping flag is 0.
struct Dci00 {  // C-RNTI, TC-RNTI
  RbRange rb;
  uint8_t time_alloc, mcs;
  bool ndi;  // TC-RNTI: reserved, false
  uint8_t rv;
  uint8_t harq_id;  // TC-RNTI: reserved, 0
  uint8_t tpc;
  friend constexpr bool operator==(const Dci00&, const Dci00&) = default;
};
struct Dci01 {  // C-RNTI; always with UL-SCH, without an SRS request
  RbRange rb;
  uint8_t time_alloc, mcs;
  bool ndi;
  uint8_t rv, harq_id;
  uint8_t dai;  // UL DAI; 3 also if no HARQ-ACK is due in this PUSCH
  uint8_t tpc, antenna_ports, n_scid;
  friend constexpr bool operator==(const Dci01&, const Dci01&) = default;
};

// --- DL --------------------------------------------------------------------------------------

struct PdschAlloc {  // in 1_0 for every RNTI
  RbRange rb;
  uint8_t time_alloc;
  bool vrb_interleaved;
  uint8_t mcs;
  friend constexpr bool operator==(const PdschAlloc&, const PdschAlloc&) = default;
};
struct Dci10 {  // C-RNTI, TC-RNTI
  PdschAlloc pdsch;
  bool ndi;
  uint8_t rv, harq_id;
  uint8_t dai;  // counter DAI; TC-RNTI: reserved, 0
  uint8_t tpc, pucch_resource, harq_timing;
  friend constexpr bool operator==(const Dci10&, const Dci10&) = default;
};
struct Dci10Si {  // SI-RNTI
  PdschAlloc pdsch;
  uint8_t rv;
  bool other_si;  // false: SIB1
  friend constexpr bool operator==(const Dci10Si&, const Dci10Si&) = default;
};
struct Dci10Ra {  // RA-RNTI
  PdschAlloc pdsch;
  uint8_t tb_scaling;  // phy::kTbScaling*
  friend constexpr bool operator==(const Dci10Ra&, const Dci10Ra&) = default;
};
struct Dci10Paging {                       // P-RNTI
  bool has_short_message, has_scheduling;  // at least one
  uint8_t short_message;  // only with has_short_message; bit 1 of TS 38.331 V17.18.0 Table 6.5-1
                          // is the most significant one
  PdschAlloc pdsch;       // only with has_scheduling, like tb_scaling
  uint8_t tb_scaling;     // phy::kTbScaling*
  friend constexpr bool operator==(const Dci10Paging&, const Dci10Paging&) = default;
};
struct PdcchOrder {  // C-RNTI: starts random access
  uint8_t preamble_index;
  uint8_t ssb_index, prach_mask_index;  // reserved, 0, if preamble_index is 0: the UE chooses
  friend constexpr bool operator==(const PdcchOrder&, const PdcchOrder&) = default;
};
struct Dci11 {  // C-RNTI; without an SRS request
  RbRange rb;
  uint8_t time_alloc, mcs;
  bool ndi;
  uint8_t rv, harq_id;
  uint8_t dai;  // counter DAI
  uint8_t tpc, pucch_resource, harq_timing, antenna_ports, n_scid;
  friend constexpr bool operator==(const Dci11&, const Dci11&) = default;
};

using MaybeDci = std::optional<DciPayload>;

// The first argument is DciSizes::css or DciSizes::uss, by the search space that carries the DCI.
// SI-, RA-, P- and TC-RNTI only use common search spaces.
[[nodiscard]] GSTACK_RT MaybeDci pack_0_0(const FallbackDci&, const Dci00&) noexcept;
[[nodiscard]] GSTACK_RT MaybeDci pack_1_0(const FallbackDci&, const Dci10&) noexcept;
[[nodiscard]] GSTACK_RT MaybeDci pack_1_0_si(const FallbackDci&, const Dci10Si&) noexcept;
[[nodiscard]] GSTACK_RT MaybeDci pack_1_0_ra(const FallbackDci&, const Dci10Ra&) noexcept;
[[nodiscard]] GSTACK_RT MaybeDci pack_1_0_paging(const FallbackDci&, const Dci10Paging&) noexcept;
[[nodiscard]] GSTACK_RT MaybeDci pack_pdcch_order(const FallbackDci&, const PdcchOrder&) noexcept;
[[nodiscard]] GSTACK_RT MaybeDci pack_0_1(const Dci01Layout&, const Dci01&) noexcept;
[[nodiscard]] GSTACK_RT MaybeDci pack_1_1(const Dci11Layout&, const Dci11&) noexcept;

[[nodiscard]] GSTACK_RT std::optional<Dci00> unpack_0_0(const FallbackDci&,
                                                        const DciPayload&) noexcept;
[[nodiscard]] GSTACK_RT std::optional<Dci10> unpack_1_0(const FallbackDci&,
                                                        const DciPayload&) noexcept;
[[nodiscard]] GSTACK_RT std::optional<Dci10Si> unpack_1_0_si(const FallbackDci&,
                                                             const DciPayload&) noexcept;
[[nodiscard]] GSTACK_RT std::optional<Dci10Ra> unpack_1_0_ra(const FallbackDci&,
                                                             const DciPayload&) noexcept;
[[nodiscard]] GSTACK_RT std::optional<Dci10Paging> unpack_1_0_paging(const FallbackDci&,
                                                                     const DciPayload&) noexcept;
[[nodiscard]] GSTACK_RT std::optional<PdcchOrder> unpack_pdcch_order(const FallbackDci&,
                                                                     const DciPayload&) noexcept;
[[nodiscard]] GSTACK_RT std::optional<Dci01> unpack_0_1(const Dci01Layout&,
                                                        const DciPayload&) noexcept;
[[nodiscard]] GSTACK_RT std::optional<Dci11> unpack_1_1(const Dci11Layout&,
                                                        const DciPayload&) noexcept;

}  // namespace gstack::ran
