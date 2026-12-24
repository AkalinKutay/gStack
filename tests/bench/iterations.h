#pragma once

#include <benchmark/benchmark.h>

#include <bit>
#include <cstdint>

namespace gstack::bench {

// Use this instead of state.iterations(): its type is unsigned in the benchmark library of Ubuntu
// 22.04 and signed in that of 24.04, so every conversion and every cast warns in one of them.
inline int64_t iterations(const benchmark::State& state) {
  return std::bit_cast<int64_t>(state.iterations());
}

}  // namespace gstack::bench
