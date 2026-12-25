#pragma once

// The PUSCHs of tests/vectors/uplink (T3) as messages of L2 and resource grids.

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "common/types.h"
#include "phy/api/messages.h"
#include "phy/common/resource_grid.h"
#include "phy/ldpc/segmentation.h"
#include "phy/uplink/pusch_grant.h"
#include "tests/phy/pusch/pusch_transmitter.h"
#include "tests/vectors/io/vector_file.h"

namespace gstack::phy::test {

struct PuschVector {
  std::string name;
  PuschCell cell{};
  uint8_t slot = 0;
  PuschPdu pdu{};
  std::vector<uint8_t> tb;
  UciBits uci;
  ResourceGrid grid{1, 106};
  // By OFDM symbol of the slot and subcarrier of the grid: the values of Owner.
  std::vector<uint8_t> owner, owner_rate_matched;
  std::vector<uint8_t> scrambled, g_ul_sch;  // packed
  uint32_t n_ul_sch_bits = 0;
  // Q' and the code, as the model has them.
  uint32_t q_harq = 0, q_harq_reserved = 0, q_csi1 = 0, q_csi2 = 0;
  uint32_t code_blocks = 0, lifting_size = 0;
};

inline PuschVector read_pusch(const vectors::Case& c) {
  PuschVector v;
  v.name = c.name();
  const auto integer = [&](const char* name) { return c[name].integer(); };
  const auto to = [&](const char* name, auto& field) {
    field = static_cast<std::remove_reference_t<decltype(field)>>(integer(name));
  };
  to("offset_to_carrier", v.cell.offset_to_carrier);
  to("carrier_n_rb", v.cell.carrier_n_rb);
  to("dmrs_type_a_position", v.cell.dmrs_type_a_position);
  v.cell.ul_harq_processes = 16;
  to("slot", v.slot);

  PuschPdu& pdu = v.pdu;
  pdu.handle = 4711;
  pdu.harq_id = 3;
  pdu.new_data = true;
  to("rnti", pdu.rnti);
  to("bwp_start", pdu.bwp_start_crb);
  pdu.bwp_size =
      static_cast<uint16_t>(v.cell.offset_to_carrier + v.cell.carrier_n_rb - pdu.bwp_start_crb);
  to("qam_order", pdu.qam_order);
  to("rv", pdu.rv);
  pdu.code_rate_x10240 = static_cast<uint16_t>(std::lround(10 * c["rate_x1024"].real()));
  to("base_graph", pdu.ldpc_base_graph);
  const int64_t lbrm_bits = integer("tbs_lbrm");
  pdu.tbs_lbrm_bytes = static_cast<uint32_t>(lbrm_bits / 8);
  to("data_scrambling_id", pdu.data_scrambling_id);
  to("dmrs_symbol_mask", pdu.dmrs_symbol_mask);
  pdu.dmrs_type = kDmrsType1;
  to("dmrs_scrambling_id", pdu.dmrs_scrambling_id);
  to("n_scid", pdu.n_scid);
  to("n_cdm_groups_no_data", pdu.n_cdm_groups_no_data);
  pdu.dmrs_ports = static_cast<uint16_t>(1U << integer("dmrs_port"));
  to("start_symbol", pdu.start_symbol);
  to("n_symbols", pdu.n_symbols);
  to("beta_offset_harq", pdu.uci.beta_offset_harq);
  to("beta_offset_csi1", pdu.uci.beta_offset_csi1);
  to("beta_offset_csi2", pdu.uci.beta_offset_csi2);
  to("alpha_scaling", pdu.uci.alpha_scaling);

  const vectors::Field& prb = c["prb"];
  const std::span<const uint16_t> prbs = prb.array<uint16_t>();
  const size_t n_rb = prb.shape()[1];
  pdu.freq_hopping = prb.shape()[0] == 2;
  pdu.second_hop_prb = pdu.freq_hopping ? prbs[n_rb] : uint16_t{0};
  const bool contiguous = size_t{prbs[n_rb - 1]} - prbs[0] + 1 == n_rb;
  pdu.freq.type = contiguous ? kFreqAllocRange : kFreqAllocBitmap;
  pdu.freq.start_vrb = prbs[0];
  pdu.freq.n_vrb = static_cast<uint16_t>(n_rb);
  if (!contiguous) {
    for (const uint16_t rb : prbs.first(n_rb)) {
      pdu.freq.vrb_bitmap.at(rb / 8U) =
          static_cast<uint8_t>(pdu.freq.vrb_bitmap.at(rb / 8U) | 0x80U >> rb % 8U);
    }
  }

  const std::span<const uint8_t> tb = c["tb"].packed_bits();
  v.tb.assign(tb.begin(), tb.end());
  pdu.tb_size_bytes = static_cast<uint32_t>(tb.size());
  const auto bits = [&](const char* name) {
    const vectors::Field* const field = c.find(name);
    return field == nullptr ? Bits{} : field->unpack_bits();
  };
  v.uci = {.harq = bits("harq"), .csi1 = bits("csi1"), .csi2 = bits("csi2")};
  pdu.uci.harq_bits = static_cast<uint16_t>(v.uci.harq.size());
  pdu.uci.csi1_bits = static_cast<uint16_t>(v.uci.csi1.size());
  pdu.uci.csi2_bits = static_cast<uint16_t>(v.uci.csi2.size());

  const auto copy = [](std::span<const uint8_t> from) {
    return std::vector<uint8_t>(from.begin(), from.end());
  };
  v.owner = copy(c["owner"].array<uint8_t>());
  const vectors::Field* const rate_matched = c.find("owner_rate_matched");
  v.owner_rate_matched = rate_matched == nullptr ? v.owner : copy(rate_matched->array<uint8_t>());
  v.scrambled = copy(c["scrambled"].packed_bits());
  v.g_ul_sch = copy(c["g_ul_sch"].packed_bits());
  v.n_ul_sch_bits = static_cast<uint32_t>(c["g_ul_sch"].size());
  to("q_harq", v.q_harq);
  to("q_harq_reserved", v.q_harq_reserved);
  to("q_csi1", v.q_csi1);
  to("q_csi2", v.q_csi2);
  to("code_blocks", v.code_blocks);
  to("z", v.lifting_size);

  v.grid.resize(1, v.cell.carrier_n_rb);
  v.grid.clear();
  const std::span<const cf32> re = c["re"].array<cf32>();
  size_t next = 0;
  const size_t width = v.grid.n_subcarriers();
  for (size_t i = 0; i < v.owner.size(); ++i) {
    if (v.owner[i] != 0) {
      v.grid.symbol(0, i / width)[i % width] = re[next++];
    }
  }
  return v;
}

// Those without and with UCI.
inline std::vector<PuschVector> read_pusch_vectors() {
  std::vector<PuschVector> all;
  for (const char* file_name : {"uplink/pusch.vec", "uplink/pusch_uci.vec"}) {
    const vectors::VectorFile file = vectors::VectorFile::open(file_name);
    for (const vectors::Case& c : file.cases()) {
      all.push_back(read_pusch(c));
    }
  }
  return all;
}

}  // namespace gstack::phy::test
