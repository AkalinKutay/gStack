#pragma once

#include <string>
#include <vector>

#include "tests/common/asn1/codecs.h"

namespace gstack::asn1::test {

// A message encoded by pycrate; tests/reference/asn1/gen_vectors.py.
struct Vector {
  std::string name;
  const Codec* codec;
  Octets octets;
};

// Reads tests/vectors/asn1/<file>; throws std::runtime_error if the file is damaged.
std::vector<Vector> read_vectors(const std::string& file);

// Returns the octets of one vector of messages.txt or later_release.txt.
Octets vector_octets(const std::string& name);

}  // namespace gstack::asn1::test
