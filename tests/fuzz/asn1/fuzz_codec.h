#pragma once

#include <algorithm>
#include <cstdio>
#include <cstdlib>

#include "tests/common/asn1/codecs.h"

namespace gstack::asn1::test {

// Input: one octet that selects the message type, then the encoded message. What can be decoded
// and encoded again must survive a second round without a change.
inline int fuzz_codec(std::span<const Codec> codecs, std::span<const uint8_t> input) {
  static Octets first(1 << 16);
  static Octets second(1 << 16);
  if (input.empty()) return 0;
  const Codec& codec = codecs[input[0] % codecs.size()];
  const auto size = codec.recode(input.subspan(1), first);
  if (!size) return 0;
  const std::span<const uint8_t> encoded(first.data(), size.value());
  const auto again = codec.recode(encoded, second);
  if (!again || !std::equal(encoded.begin(), encoded.end(), second.begin(),
                            second.begin() + static_cast<ptrdiff_t>(again.value()))) {
    std::fprintf(stderr, "%.*s: encoding is not stable: %s\n", static_cast<int>(codec.type.size()),
                 codec.type.data(), again ? "octets differ" : again.error().message.c_str());
    std::abort();
  }
  return 0;
}

}  // namespace gstack::asn1::test
