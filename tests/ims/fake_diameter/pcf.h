#pragma once

#include <map>
#include <string>
#include <string_view>

#include "tests/ims/fake_diameter/answer.h"
#include "tests/ims/fake_diameter/codec.h"

namespace gstack::fake_diameter {

struct AfSession {
  std::string framed_ip;  // of the UE
  std::string pcscf;      // Origin-Host of the P-CSCF that owns the session
};

// The PCF side of Rx: TS 29.214 V17.6.0 4.4. Every service is authorized; Node::override_answer
// makes it refuse. The requests have passed check_request (grammar.h).
class Pcf {
 public:
  Answer aa(const AvpList& request);
  Answer session_termination(const AvpList& request);

  // By Session-Id. They outlive the connection of the P-CSCF.
  const std::map<std::string, AfSession, std::less<>>& sessions() const { return sessions_; }

 private:
  std::map<std::string, AfSession, std::less<>> sessions_;
};

}  // namespace gstack::fake_diameter
