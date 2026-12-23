#include "tests/ims/fake_diameter/pcf.h"

namespace gstack::fake_diameter {

Answer Pcf::aa(const AvpList& request) {
  const std::string session = request.text(avp::kSessionId).value_or("");
  if (sessions_.contains(session)) return {};
  // The binding to an IP-CAN session needs the address of the UE: TS 29.214 V17.6.0 4.4.1.
  const Avp* address = request.find(avp::kFramedIpAddress);
  if (address == nullptr) return Answer::missing(avp::kFramedIpAddress);
  sessions_.emplace(session, AfSession{ipv4_from_octets(address->data).value_or(""),
                                       request.text(avp::kOriginHost).value_or("")});
  return {};
}

Answer Pcf::session_termination(const AvpList& request) {
  if (sessions_.erase(request.text(avp::kSessionId).value_or("")) == 0) {
    return Answer::error(ResultValue::base(result::kUnknownSessionId));
  }
  return {};
}

}  // namespace gstack::fake_diameter
