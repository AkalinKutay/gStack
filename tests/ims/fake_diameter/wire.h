#pragma once

#include <stdexcept>
#include <string>
#include <string_view>

#include "tests/ims/fake_diameter/bytes.h"

namespace gstack::fake_diameter {

// Messages written down by hand from the AVP tables: hex digits, and 'text' for ASCII octets.
// Lengths and padding are part of the notation; nothing is computed. White space is ignored.
inline Bytes wire(std::string_view text) {
  Bytes bytes;
  std::string digits;
  const auto flush = [&] {
    const auto part = from_hex(digits);
    if (!part) throw std::invalid_argument("wire: bad hex: " + digits);
    bytes.insert(bytes.end(), part->begin(), part->end());
    digits.clear();
  };
  bool quoted = false;
  for (const char c : text) {
    if (c == '\'') {
      flush();
      quoted = !quoted;
    } else if (quoted) {
      bytes.push_back(static_cast<uint8_t>(c));
    } else if (c != ' ' && c != '\n') {
      digits += c;
    }
  }
  flush();
  return bytes;
}

}  // namespace gstack::fake_diameter
