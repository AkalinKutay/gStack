#pragma once

#include <optional>

#include "tests/ims/fake_diameter/answer.h"
#include "tests/ims/fake_diameter/codec.h"

namespace gstack::fake_diameter {

// Checks a request with a known command against its definition (RFC 6733 5.3 to 5.5,
// TS 29.229 V17.3.0 6.1, TS 29.214 V17.6.0 5.6) and returns the answer to the first violation:
//   3009  M bit missing                 5009  AVP too often
//   5001  unknown AVP with the M bit    5014  wrong length, broken group
//   5004  undefined enumeration value, groups nested too deeply
//   5005  required AVP missing
// Kamailio puts four Flow-Descriptions into a Media-Sub-Component, two more than TS 29.214 5.3.18
// allows; docs/ims.md 6.5 accepts them. An M bit that the table does not have is accepted as well:
// the AVP is understood.
std::optional<Answer> check_request(const Message& request);

}  // namespace gstack::fake_diameter
