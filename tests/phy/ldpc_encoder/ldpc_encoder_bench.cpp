#include <benchmark/benchmark.h>

#include <cstdint>
#include <vector>

#include "phy/ldpc/encoder.h"
#include "tests/phy/ldpc_encoder/cycle_counter.h"

namespace gstack::phy {
namespace {

using test::run_and_count;

// Arguments: base graph, Z_c, number of rows. Items: bits of all rows.
void encode_block(benchmark::State& state) {
  const auto base_graph = static_cast<uint8_t>(state.range(0));
  const auto z = static_cast<uint16_t>(state.range(1));
  const uint64_t rows = (uint64_t{1} << state.range(2)) - 1;
  LdpcInfoBits c{};
  for (size_t i = 0; i < (base_graph == 1 ? 22U : 10U) * z / 64; ++i) {
    c.words[i] = 0x9E3779B97F4A7C15 * (i + 1);
  }
  LdpcCodedBits d{};
  run_and_count(state, static_cast<double>(state.range(2) * z), [&] {
    benchmark::DoNotOptimize(c);
    encode(base_graph, z, rows, c, d);
    benchmark::DoNotOptimize(d);
  });
}
BENCHMARK(encode_block)
    ->Args({1, 384, 4})
    ->Args({1, 384, 27})
    ->Args({1, 384, 46})
    ->Args({1, 352, 4})
    ->Args({1, 208, 4})
    ->Args({1, 64, 4})
    ->Args({2, 384, 4})
    ->Args({2, 384, 42})
    ->Args({2, 20, 42});

// Argument: bytes of the TB, whose first code block is prepared.
void make_code_block(benchmark::State& state) {
  const std::vector<uint8_t> tb(static_cast<size_t>(state.range(0)), 0x5A);
  const LdpcSegmentation s = segment(1, static_cast<uint32_t>(state.range(0)), 0).value();
  LdpcInfoBits c{};
  run_and_count(state, s.info_bits, [&] {
    benchmark::DoNotOptimize(tb.data());
    code_block(s, tb.data(), 0x123456, 0, c);
    benchmark::DoNotOptimize(c);
  });
}
BENCHMARK(make_code_block)->Arg(13062);

}  // namespace
}  // namespace gstack::phy
