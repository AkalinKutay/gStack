#include "ran/mac/dci/cce.h"

#include <array>

#include "common/time/slot_point.h"

namespace gstack::ran {
namespace {

constexpr uint32_t kD = 65537;

// Y(n) = (A Y(n - 1)) mod D with Y(-1) = RNTI, so Y(n) = (RNTI A^(n + 1)) mod D. The table holds
// the powers of A for coreset_id mod 3.
using Powers = std::array<std::array<uint32_t, kSlotsPerFrame>, 3>;
constexpr Powers kPowers = [] {
  constexpr std::array<uint32_t, 3> kA = {39827, 39829, 39839};
  Powers powers{};
  for (size_t p = 0; p < kA.size(); ++p) {
    uint64_t power = 1;
    for (uint32_t& entry : powers[p]) {
      power = power * kA[p] % kD;
      entry = static_cast<uint32_t>(power);
    }
  }
  return powers;
}();

}  // namespace

uint32_t uss_hash(Rnti c_rnti, uint8_t coreset_id, uint8_t slot) noexcept {
  GSTACK_ASSERT(slot < kSlotsPerFrame);
  return static_cast<uint32_t>(uint64_t{c_rnti} * kPowers[coreset_id % 3][slot] % kD);
}

CceList cce_candidates(uint32_t hash, uint8_t n_cce, uint8_t aggregation_level,
                       uint8_t n_candidates) noexcept {
  CceList first_cces;
  const uint32_t level = aggregation_level;
  if (level == 0 || n_cce < level) {
    return first_cces;
  }
  const uint32_t n_positions = n_cce / level;
  for (uint32_t m = 0; m < n_candidates; ++m) {
    const uint32_t position = (hash + m * n_cce / (level * n_candidates)) % n_positions;
    first_cces.push_back(static_cast<uint8_t>(level * position));
  }
  return first_cces;
}

}  // namespace gstack::ran
