#pragma once

#include <memory>

#include "common/result.h"
#include "phy/api/l1.h"

namespace gstack::phy {

// CpuL1, the back end "cpu" (phy.md 6.5): L1 in the threads l1-dl, l1-rx and l1-ul of the plan.
// l1-dl makes the DL and is the one that knows the state of the cell.
[[nodiscard]] Result<std::unique_ptr<L1>> make_cpu_l1(const L1Options& options);

}  // namespace gstack::phy
