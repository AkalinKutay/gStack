#include "tests/ims/client/deviations.h"

#include <algorithm>

namespace gstack::ims_client {

std::span<const std::pair<std::string_view, Deviation>> deviation_names() noexcept {
  static constexpr std::array<std::pair<std::string_view, Deviation>, 5> kNames{
      {{"traffic_on_new_sa", Deviation::traffic_on_new_sa},
       {"failure_on_new_sa", Deviation::failure_on_new_sa},
       {"server_port_change", Deviation::server_port_change},
       {"via_port", Deviation::via_port},
       {"route", Deviation::route}}};
  return kNames;
}

bool Deviations::tolerates(Deviation deviation, const std::string& detail) const {
  const bool tolerated = std::ranges::find(tolerated_, deviation) != tolerated_.end();
  const auto names = deviation_names();
  const auto name =
      std::ranges::find(names, deviation, &std::pair<std::string_view, Deviation>::second);
  events_.emit("deviation",
               {{"kind", std::string(name->first)}, {"tolerated", tolerated}, {"detail", detail}});
  return tolerated;
}

}  // namespace gstack::ims_client
