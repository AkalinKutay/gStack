#pragma once

#include <memory>

#include "phy/api/l1.h"
#include "tests/phy/backend/bench.h"
#include "tests/phy/backend/faults.h"

namespace gstack::phy::backend {

// The smallest back end that keeps the contract of docs/phy.md 6 in stepped mode. It works in the
// thread that calls step(), and it is slow and simple: it shows that the common tests can be passed
// and, with a fault, that they notice it.
std::unique_ptr<L1> make_reference_l1(const L1Options& options, Fault fault = Fault::None);
L1Factory reference_factory(Fault fault);

}  // namespace gstack::phy::backend
