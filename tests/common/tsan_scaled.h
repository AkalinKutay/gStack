#pragma once

#include <concepts>

namespace gstack {

// Length of a simulation in one thread, and the counts expected from it: a fifth with TSan, which
// makes it up to 40 times slower and has little to find there.
template <std::integral Count>
constexpr Count tsan_scaled(Count count) noexcept {
#if defined(__SANITIZE_THREAD__)
  return count / 5;
#else
  return count;
#endif
}

}  // namespace gstack
