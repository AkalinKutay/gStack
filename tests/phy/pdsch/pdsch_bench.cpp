// Time and core cycles of one PDSCH, from the TB to the grid. phy.md 5.4 allows
// 210 000 cycles for the whole 40 MHz carrier, 100 us at 2.1 GHz.

#include <benchmark/benchmark.h>

#include <cstdint>
#include <optional>
#include <vector>

#include "phy/common/tb_size.h"
#include "phy/downlink/pdsch.h"
#include "phy/ldpc/segmentation.h"
#include "tests/phy/ldpc_encoder/cycle_counter.h"

namespace gstack::phy {
namespace {

constexpr uint16_t mask(uint32_t a, uint32_t b) { return static_cast<uint16_t>(1U << a | 1U << b); }

// The whole carrier: symbols 1 to 13, DM-RS in 2 and 11.
PdschPdu make_pdu(uint16_t n_rb) {
  PdschPdu pdu{};
  pdu.rnti = 0x4601;
  pdu.new_data = true;
  pdu.bwp_size = n_rb;
  pdu.qam_order = 8;
  pdu.code_rate_x10240 = 9480;
  pdu.tbs_lbrm_bytes = (n_rb > 66 ? 122976U : 75792U) / 8;
  pdu.data_scrambling_id = 500;
  pdu.n_layers = 1;
  pdu.dmrs_symbol_mask = mask(2, 11);
  pdu.dmrs_type = kDmrsType1;
  pdu.dmrs_scrambling_id = 500;
  pdu.n_cdm_groups_no_data = 2;
  pdu.dmrs_ports = 1;
  pdu.freq.type = kFreqAllocRange;
  pdu.freq.n_vrb = n_rb;
  pdu.vrb_bundle_size = 2;
  pdu.start_symbol = 1;
  pdu.n_symbols = 13;
  pdu.rate_match_ssb = true;
  pdu.power_offset_db = 1;
  return pdu;
}

void run(benchmark::State& state, PdschPdu& pdu, uint16_t n_rb) {
  ConfigRequest cell{};
  cell.dl_carrier_center_arfcn = 632628;
  cell.ssb_arfcn = 632640;  // phy.md 1.3
  cell.carrier_n_rb = n_rb;
  cell.dmrs_type_a_position = 2;
  const std::optional<PdschEncoder> encoder = PdschEncoder::create(cell);
  const uint32_t n_re = 132U * pdu.freq.n_vrb;
  const uint32_t bits = expected_tb_bits(n_re, pdu.code_rate_x10240, pdu.qam_order);
  pdu.tb_size_bytes = bits / 8;
  pdu.ldpc_base_graph = select_base_graph(bits, pdu.code_rate_x10240);
  const std::vector<uint8_t> tb(pdu.tb_size_bytes, 0x5A);
  ResourceGrid grid(1, n_rb);
  const SlotPoint slot{.hsfn = 0, .sfn = 0, .slot = 7};
  if (!encoder || !encoder->encode(slot, pdu, tb, 0, grid)) {
    state.SkipWithError("invalid PDSCH");
    return;
  }
  // By its address: DoNotOptimize() on the PDU itself makes g++ 11 overwrite it.
  const PdschPdu* input = &pdu;
  bool sent = true;
  test::run_and_count(state, n_re, [&] {
    benchmark::DoNotOptimize(input);
    sent = encoder->encode(slot, *input, tb, 0, grid) && sent;
    benchmark::ClobberMemory();
  });
  if (!sent) {
    state.SkipWithError("not every PDSCH was sent");
  }
}

// Arguments: RBs, Q_m, code rate * 10240, redundancy version.
void full_carrier(benchmark::State& state) {
  const auto n_rb = static_cast<uint16_t>(state.range(0));
  PdschPdu pdu = make_pdu(n_rb);
  pdu.qam_order = static_cast<uint8_t>(state.range(1));
  pdu.code_rate_x10240 = static_cast<uint16_t>(state.range(2));
  pdu.rv = static_cast<uint8_t>(state.range(3));
  run(state, pdu, n_rb);
}
BENCHMARK(full_carrier)
    ->Args({51, 8, 9480, 0})
    ->Args({106, 8, 9480, 0})
    ->Args({51, 8, 9480, 2})
    ->Args({106, 8, 9480, 2})
    ->Args({106, 6, 9480, 0})
    ->Args({106, 6, 4660, 0})
    ->Args({106, 4, 3780, 0})
    ->Args({106, 2, 1200, 0});

// Argument: RBs. Interleaved in bundles of 2 RBs.
void interleaved(benchmark::State& state) {
  const auto n_rb = static_cast<uint16_t>(state.range(0));
  PdschPdu pdu = make_pdu(n_rb);
  pdu.vrb_interleaved = true;
  run(state, pdu, n_rb);
}
BENCHMARK(interleaved)->Arg(51)->Arg(106);

// Argument: RBs. Two symbols with TRS and one with a CQI resource.
void around_csi_rs(benchmark::State& state) {
  const auto n_rb = static_cast<uint16_t>(state.range(0));
  PdschPdu pdu = make_pdu(n_rb);
  pdu.reserved.push_back(
      {.start_crb = 0, .n_rb = n_rb, .symbol_mask = mask(5, 9), .re_mask = 0x111});
  pdu.reserved.push_back({.start_crb = 0, .n_rb = n_rb, .symbol_mask = 1U << 13, .re_mask = 8});
  run(state, pdu, n_rb);
}
BENCHMARK(around_csi_rs)->Arg(51)->Arg(106);

// Argument: RBs of the PDSCH in a 40 MHz carrier: what a PDSCH costs besides
// its bits.
void small(benchmark::State& state) {
  PdschPdu pdu = make_pdu(106);
  pdu.freq.n_vrb = static_cast<uint16_t>(state.range(0));
  run(state, pdu, 106);
}
BENCHMARK(small)->Arg(1)->Arg(13);

}  // namespace
}  // namespace gstack::phy
