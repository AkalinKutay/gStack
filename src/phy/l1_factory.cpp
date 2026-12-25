#include <memory>
#include <string>
#include <string_view>

#include "phy/api/l1.h"
#include "phy/processor/cpu_l1.h"

namespace gstack::phy {

Result<std::unique_ptr<L1>> make_l1(std::string_view backend, const L1Options& options) {
  if (backend == "cpu") {
    return make_cpu_l1(options);
  }
  if (backend == "cuda") {
    return Error{Errc::unsupported, "this build has no L1 back end \"cuda\""};
  }
  return Error{Errc::invalid_argument, "unknown L1 back end \"" + std::string(backend) + "\""};
}

}  // namespace gstack::phy
