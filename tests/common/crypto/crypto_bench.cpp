// One packet per iteration, warm caches. Run it pinned: taskset -c <cpu>.

#include <benchmark/benchmark.h>

#include <string>
#include <vector>

#include "common/crypto/cipher.h"
#include "common/crypto/integrity.h"
#include "common/crypto/kernels.h"

namespace gstack::crypto {
namespace {

Key128 bench_key() {
  Key128 key;
  for (size_t i = 0; i < Key128::size(); ++i) {
    key.data()[i] = static_cast<uint8_t>(i * 7 + 1);
  }
  return key;
}

void set_bytes(benchmark::State& state, int64_t packets_per_iteration) {
  state.SetBytesProcessed(static_cast<int64_t>(state.iterations()) * packets_per_iteration *
                          state.range(0));
}

template <class Cipher, class Kernels>
void crypt(benchmark::State& state, const Kernels* kernels) {
  const Cipher cipher(bench_key(), *kernels);
  std::vector<uint8_t> data(static_cast<size_t>(state.range(0)));
  uint32_t count = 0;
  for (auto _ : state) {
    cipher.crypt(count++, 1, 1, data);
    benchmark::DoNotOptimize(data.data());
    benchmark::ClobberMemory();
  }
  set_bytes(state, 1);
}

template <class Integrity, class Kernels>
void mac(benchmark::State& state, const Kernels* kernels) {
  const Integrity integrity(bench_key(), *kernels);
  const std::vector<uint8_t> data(static_cast<size_t>(state.range(0)));
  uint32_t count = 0;
  for (auto _ : state) {
    benchmark::DoNotOptimize(integrity.mac(count++, 1, 1, data));
  }
  set_bytes(state, 1);
}

// Four packets per iteration.
template <class Integrity, class Kernels>
void mac4(benchmark::State& state, const Kernels* kernels) {
  const Integrity integrity(bench_key(), *kernels);
  const std::vector<uint8_t> data(static_cast<size_t>(state.range(0)));
  uint32_t count = 0;
  uint32_t macs[4];
  for (auto _ : state) {
    integrity.mac4({{count, 1, 1, data},
                    {count + 1, 1, 1, data},
                    {count + 2, 1, 1, data},
                    {count + 3, 1, 1, data}},
                   macs);
    count += 4;
    benchmark::DoNotOptimize(macs);
  }
  set_bytes(state, 4);
}

// Voice or TCP acknowledgement, medium, full-size packet.
void sizes(benchmark::internal::Benchmark* b) { b->Arg(64)->Arg(300)->Arg(1400); }

const bool kRegistered = [] {
  for (const detail::AesKernels* k : detail::runnable_aes_kernels()) {
    const std::string path = std::string("/") + k->name;
    benchmark::RegisterBenchmark(("nea2" + path).c_str(), crypt<Nea2, detail::AesKernels>, k)
        ->Apply(sizes);
    benchmark::RegisterBenchmark(("nia2" + path).c_str(), mac<Nia2, detail::AesKernels>, k)
        ->Apply(sizes);
    benchmark::RegisterBenchmark(("nia2_x4" + path).c_str(), mac4<Nia2, detail::AesKernels>, k)
        ->Apply(sizes);
  }
  for (const detail::Snow3gKernels* k : detail::runnable_snow3g_kernels()) {
    const std::string path = std::string("/") + k->name;
    benchmark::RegisterBenchmark(("nea1" + path).c_str(), crypt<Nea1, detail::Snow3gKernels>, k)
        ->Apply(sizes);
    benchmark::RegisterBenchmark(("nia1" + path).c_str(), mac<Nia1, detail::Snow3gKernels>, k)
        ->Apply(sizes);
  }
  return true;
}();

}  // namespace
}  // namespace gstack::crypto
