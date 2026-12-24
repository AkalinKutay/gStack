// Time and core cycles of one DCI, from its bits to the grid of a 40 MHz carrier. phy.md 5.4 allows
// 17 000 cycles, 8 us at 2.1 GHz.

#include <benchmark/benchmark.h>

#include <cstdint>

#include "phy/downlink/pdcch.h"
#include "tests/phy/ldpc_encoder/cycle_counter.h"

namespace gstack::phy {
namespace {

DciPdu make_dci(uint8_t aggregation_level, uint16_t payload_bits) {
  DciPdu dci{};
  dci.rnti = 0x4601;
  dci.scrambling_rnti = 0x4601;
  dci.scrambling_id = 500;
  dci.aggregation_level = aggregation_level;
  dci.power_offset_db = 1;
  dci.payload_bits = payload_bits;
  dci.payload.fill(0x5A);
  return dci;
}

void run(benchmark::State& state, PdcchPdu& pdu) {
  const PdcchEncoder encoder(0);
  ResourceGrid grid(1, 106);
  uint32_t invalid = 0;
  uint16_t round = 0;
  test::run_and_count(state, static_cast<double>(pdu.dci.size()), [&] {
    // Another RNTI and slot every time, as in a cell.
    ++round;
    pdu.dci[0].rnti = round;
    invalid |=
        encoder.encode({.hsfn = 0, .sfn = 0, .slot = static_cast<uint8_t>(round % 20)}, pdu, grid);
    benchmark::ClobberMemory();
  });
  if (invalid != 0) {
    state.SkipWithError("the DCI is invalid");
  }
}

// CORESET 0: 48 RBs, one symbol, interleaved. Arguments: aggregation level, payload bits.
void common_search_space(benchmark::State& state) {
  PdcchPdu pdu{};
  pdu.bwp_start_crb = 27;
  pdu.bwp_size = 48;
  pdu.n_symbols = 1;
  pdu.cce_reg_mapping = kCceRegInterleaved;
  pdu.reg_bundle_size = 6;
  pdu.interleaver_size = 2;
  pdu.shift_index = 41;
  pdu.coreset_type = kCoreset0;
  pdu.dci.push_back(
      make_dci(static_cast<uint8_t>(state.range(0)), static_cast<uint16_t>(state.range(1))));
  run(state, pdu);
}
BENCHMARK(common_search_space)->Args({4, 41})->Args({8, 41});

// The CORESET of the UEs: 102 RBs. Arguments: aggregation level, payload bits, REG bundle size
// (2: interleaved), symbols, wideband DM-RS.
void ue_search_space(benchmark::State& state) {
  PdcchPdu pdu{};
  pdu.bwp_size = 106;
  pdu.n_symbols = static_cast<uint8_t>(state.range(3));
  pdu.freq_domain_bitmap = uint64_t{0xFFFF} << 29;
  pdu.reg_bundle_size = static_cast<uint8_t>(state.range(2));
  if (pdu.reg_bundle_size != 6) {
    pdu.cce_reg_mapping = kCceRegInterleaved;
    pdu.interleaver_size = 6;
  }
  pdu.coreset_type = kCoresetOther;
  pdu.precoder_granularity = static_cast<uint8_t>(state.range(4));
  pdu.dci.push_back(
      make_dci(static_cast<uint8_t>(state.range(0)), static_cast<uint16_t>(state.range(1))));
  run(state, pdu);
}
BENCHMARK(ue_search_space)
    ->Args({1, 45, 6, 1, 0})
    ->Args({2, 50, 6, 1, 0})
    ->Args({4, 50, 6, 1, 0})
    ->Args({8, 62, 6, 1, 0})
    ->Args({16, 140, 6, 1, 0})
    ->Args({16, 140, 2, 1, 0})
    ->Args({16, 140, 3, 3, 1});

}  // namespace
}  // namespace gstack::phy
