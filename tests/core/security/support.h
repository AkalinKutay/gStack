#pragma once

#include <gtest/gtest.h>

#include <map>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

#include "core/security/api.h"

namespace gstack::core::test {

Bytes from_hex(std::string_view hex);
inline Bytes to_bytes(BytesView octets) { return {octets.begin(), octets.end()}; }
Bytes operator+(const Bytes& a, const Bytes& b);

// `octets` in a type of N octets: Rand, Auts, std::array, SecretBytes.
template <class T>
T fixed(BytesView octets) {
  T out{};
  std::span<uint8_t> to;
  if constexpr (requires { out.v; }) {
    to = out.v;
  } else {
    to = {out.data(), out.size()};
  }
  EXPECT_EQ(octets.size(), to.size());
  std::copy_n(octets.begin(), std::min(octets.size(), to.size()), to.begin());
  return out;
}

inline uint64_t number(BytesView big_endian) {
  uint64_t value = 0;
  for (const uint8_t octet : big_endian) {
    value = value << 8 | octet;
  }
  return value;
}

// A line of vectors_3gpp.txt; extract_vectors.py describes them.
struct Vector {
  std::string source;  // document and clause
  std::map<std::string, Bytes, std::less<>> fields;

  bool has(std::string_view name) const { return fields.contains(name); }
  const Bytes& operator[](std::string_view name) const { return fields.find(name)->second; }
  friend std::ostream& operator<<(std::ostream& out, const Vector& v) { return out << v.source; }
};
std::vector<Vector> vectors(std::string_view kind);

}  // namespace gstack::core::test
