#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include "tests/phy/backend/bench.h"

namespace gstack::phy::backend {

// The rows for L1 in the table of docs/phy.md 8.2. What of the contract needs no UL stands apart: a
// back end whose UL is not written yet passes it as well.
enum class Row : uint8_t { Downlink, DownlinkContract, Uplink, UplinkContract };

// One test of a back end. It reports with the macros of GoogleTest and throws if it cannot go on.
struct L1Check {
  const char* name;
  Row row;
  void (*run)(const L1Factory&);
};

std::span<const L1Check> downlink_checks() noexcept;
std::span<const L1Check> downlink_contract_checks() noexcept;
std::span<const L1Check> uplink_checks() noexcept;
std::span<const L1Check> uplink_contract_checks() noexcept;
// All of them.
std::vector<L1Check> l1_checks();

}  // namespace gstack::phy::backend
