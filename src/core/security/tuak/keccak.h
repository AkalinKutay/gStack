#pragma once

#include <array>
#include <cstdint>

namespace gstack::core::security {

// Keccak-f[1600], TS 35.231 V17.0.0 Annex C. Lane 5y + x holds a[x][y], bit z of it is a[x][y][z].
// No branch or address depends on the state, and no copy of it stays behind.
using KeccakState = std::array<uint64_t, 25>;
void keccak_f1600(KeccakState& a) noexcept;

}  // namespace gstack::core::security
