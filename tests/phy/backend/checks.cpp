#include "tests/phy/backend/checks.h"

namespace gstack::phy::backend {

std::vector<L1Check> l1_checks() {
  std::vector<L1Check> all;
  for (const std::span<const L1Check> row :
       {downlink_checks(), downlink_contract_checks(), uplink_checks(), uplink_contract_checks()}) {
    all.insert(all.end(), row.begin(), row.end());
  }
  return all;
}

}  // namespace gstack::phy::backend
