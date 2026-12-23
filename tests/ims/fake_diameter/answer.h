#pragma once

#include <cstdint>
#include <utility>

#include "tests/ims/fake_diameter/codec.h"

namespace gstack::fake_diameter {

// Result-Code or Experimental-Result, never both: TS 29.229 V17.3.0 6.2.
struct ResultValue {
  uint32_t code = result::kSuccess;
  bool experimental = false;

  static ResultValue base(uint32_t code) { return {code, false}; }
  static ResultValue vendor(uint32_t code) { return {code, true}; }
  friend bool operator==(const ResultValue&, const ResultValue&) = default;
};

// RFC 6733 7.1.5 and 7.5: what Failed-AVP shows for a missing AVP, a value of the smallest valid
// length filled with zeros.
inline Avp example_avp(const AvpDef& def) {
  size_t length = 0;
  if (def.type == AvpType::unsigned32 || def.type == AvpType::ipv4) length = 4;
  if (def.type == AvpType::address) length = 6;
  return *AvpList().add(def, ByteView(Bytes(length))).begin();
}

// The part of an answer that the application decides.
struct Answer {
  ResultValue result;
  AvpList avps;

  static Answer error(ResultValue result) { return {result, {}}; }
  static Answer failed(uint32_t code, const Avp& avp) {
    Answer answer = error(ResultValue::base(code));
    answer.avps.add(avp::kFailedAvp, AvpList().add(avp));
    return answer;
  }
  static Answer missing(const AvpDef& def) { return failed(result::kMissingAvp, example_avp(def)); }
};

}  // namespace gstack::fake_diameter
