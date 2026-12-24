#include "phy/downlink/pdsch.h"

#include <array>
#include <cmath>
#include <cstddef>

#include "common/types.h"
#include "phy/common/frequency.h"
#include "phy/common/limits.h"
#include "phy/common/tb_size.h"
#include "phy/crc/crc.h"
#include "phy/ldpc/encoder.h"
#include "phy/ldpc/rate_match.h"
#include "phy/ldpc/segmentation.h"
#include "phy/modulation/constellation.h"
#include "phy/sequences/gold.h"

namespace gstack::phy {
namespace {

constexpr uint16_t kSiRnti = 0xFFFF;             // TS 38.321 V17.15.0 Table 7.1-1
constexpr uint16_t kPRnti = 0xFFFE;              // the same
constexpr uint32_t kMaxSiTbBits = 2976;          // TS 38.214 V17.16.0 5.1.3.2
constexpr uint32_t kSsbRbs = 20;                 // TS 38.211 V17.11.0 7.4.3.1
constexpr uint16_t kMaxDataScramblingId = 1023;  // TS 38.211 V17.11.0 7.3.1.1

// What the RNTI and the DCI leave open. All common search spaces have DCI 1_0; PdschResources
// checks what it says about the DM-RS symbols and the RBs.
bool fits_dci(const PdschPdu& pdu) noexcept {
  const bool common = pdu.vrb_context != kVrbDedicated;
  const bool system = pdu.rnti == kSiRnti;
  const bool paging = pdu.rnti == kPRnti;
  // The DM-RS count from CORESET 0 only for the SI-RNTI, TS 38.211 V17.11.0 7.4.1.1.2; n_SCID is 0
  // without a field for it, 7.4.1.1.1.
  if ((pdu.vrb_context == kVrbType0Css && !system) || (common && pdu.n_scid != 0)) {
    return false;
  }
  // TS 38.213 V17.14.0 10.1; TS 38.214 V17.16.0 5.1.3.1.
  if ((system || paging) && (!common || pdu.qam_order != 2)) {
    return false;
  }
  // Only the RA-RNTI and the P-RNTI scale, TS 38.214 V17.16.0 5.1.3.2.
  return pdu.tb_scaling == kTbScaling1 ||
         (pdu.tb_scaling <= kTbScalingQuarter && pdu.vrb_context == kVrbCss && !system);
}

// What does not depend on the place of the PDSCH.
bool is_known(const PdschPdu& pdu, size_t tb_bytes) noexcept {
  return is_qam_order(pdu.qam_order) && pdu.rv < 4 && pdu.n_layers == 1 && pdu.dmrs_ports == 1 &&
         pdu.dmrs_type == kDmrsType1 && pdu.n_scid <= 1 &&
         pdu.data_scrambling_id <= kMaxDataScramblingId && std::isfinite(pdu.power_offset_db) &&
         fits_dci(pdu) && tb_bytes == pdu.tb_size_bytes &&
         (pdu.rnti != kSiRnti || 8 * tb_bytes <= kMaxSiTbBits);
}

// Of a new TB. For the others only L2 knows the MCS that gave the size (phy.md 2.3).
bool is_expected_size(const PdschPdu& pdu, uint32_t n_re) noexcept {
  const uint32_t rate = pdu.code_rate_x10240;
  if (rate == 0 || rate > 10240) {
    return false;
  }
  const uint32_t bits = expected_tb_bits(n_re, rate, pdu.qam_order, pdu.tb_scaling);
  return bits == uint64_t{8} * pdu.tb_size_bytes &&
         pdu.ldpc_base_graph == select_base_graph(bits, rate);
}

}  // namespace

std::optional<PdschEncoder> PdschEncoder::create(const ConfigRequest& cell) noexcept {
  const std::optional<SsbPlacement> ssb = place_ssb({.center_arfcn = cell.dl_carrier_center_arfcn,
                                                     .offset_to_carrier = cell.offset_to_carrier,
                                                     .n_rb = cell.carrier_n_rb},
                                                    cell.ssb_arfcn);
  if (!ssb || cell.carrier_n_rb > kMaxCarrierRb ||
      (cell.dmrs_type_a_position != 2 && cell.dmrs_type_a_position != 3)) {
    return std::nullopt;
  }
  const uint32_t begin = uint32_t{ssb->first_rb} - cell.offset_to_carrier;
  const uint32_t end = begin + kSsbRbs + (ssb->k_ssb != 0 ? 1U : 0U);
  const detail::PdschCell layout{.offset_to_carrier = cell.offset_to_carrier,
                                 .dmrs_type_a_position = cell.dmrs_type_a_position,
                                 .ssb_begin = static_cast<uint16_t>(begin),
                                 .ssb_end = static_cast<uint16_t>(end)};
  return PdschEncoder(layout);
}

bool PdschEncoder::encode(SlotPoint slot, const PdschPdu& pdu, std::span<const uint8_t> tb,
                          uint8_t ssb_blocks, ResourceGrid& grid) const noexcept {
  detail::PdschResources resources;
  // With I_LBRM = 1, TS 38.212 V17.13.0 7.2.5; segment() takes 0 for no limit.
  if (!is_known(pdu, tb.size()) || pdu.tbs_lbrm_bytes == 0 ||
      !resources.init(pdu, cell_, ssb_blocks, static_cast<uint32_t>(grid.n_rb())) ||
      (pdu.new_data && !is_expected_size(pdu, resources.tbs_n_re()))) {
    return false;
  }
  const std::optional<LdpcSegmentation> segmentation =
      segment(pdu.ldpc_base_graph, pdu.tb_size_bytes, pdu.tbs_lbrm_bytes);
  // Every code block needs a bit.
  if (!segmentation || resources.n_re() < segmentation->n_blocks) {
    return false;
  }

  // All code blocks go to one string of bits, which is scrambled in place and then modulated
  // straight into the grid. Not cleared: only the G bits that are written are read.
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-member-init)
  alignas(kCacheLine) std::array<uint8_t, kMaxRateMatchedBits / 8> g;
  const uint32_t g_bits = resources.n_re() * pdu.qam_order;
  const LdpcRateMatching rm = rate_matching(*segmentation, pdu.rv, pdu.qam_order);
  const uint32_t tb_crc = crc(tb_crc_type(segmentation->tb_bits), tb.data(), segmentation->tb_bits);
  LdpcInfoBits c;   // NOLINT(cppcoreguidelines-pro-type-member-init): code_block() writes all
  LdpcCodedBits d;  // NOLINT(cppcoreguidelines-pro-type-member-init): encode() writes all
  size_t at = 0;
  for (uint32_t r = 0; r < segmentation->n_blocks; ++r) {
    const uint32_t e = rate_matched_bits(g_bits, pdu.qam_order, segmentation->n_blocks, r);
    code_block(*segmentation, tb.data(), tb_crc, r, c);
    gstack::phy::encode(segmentation->base_graph, segmentation->lifting_size,
                        transmitted_rows(rm, e), c, d);
    rate_match(rm, d, e, g.data(), at);
    at += e;
  }
  gold_scramble(detail::pdsch_c_init(pdu.rnti, pdu.data_scrambling_id), 0, g_bits, g.data());

  const float amplitude = std::pow(10.0F, pdu.power_offset_db / 20);
  resources.write_data(pdu.qam_order, g.data(), amplitude, grid);
  resources.write_dmrs(slot.slot, pdu.dmrs_scrambling_id, pdu.n_scid, amplitude, grid);
  return true;
}

}  // namespace gstack::phy
