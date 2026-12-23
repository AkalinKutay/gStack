// Writes the messages of tests/vectors/asn1 as fuzz inputs: write_seeds <rrc|ngap> <directory>

#include <cstdio>
#include <exception>
#include <fstream>
#include <string>

#include "tests/common/asn1/vectors.h"

namespace gstack::asn1::test {
namespace {

int write_seeds(const std::string& module, const std::string& directory) {
  const std::span<const Codec> codecs =
      module == "rrc" ? std::span<const Codec>(kRrcCodecs) : std::span<const Codec>(kNgapCodecs);
  int written = 0;
  for (const char* file : {"messages.txt", "later_release.txt"}) {
    for (const Vector& vector : read_vectors(file)) {
      size_t index = 0;
      while (index < codecs.size() && &codecs[index] != vector.codec) ++index;
      if (index == codecs.size()) continue;
      std::ofstream out(directory + "/" + vector.name, std::ios::binary);
      out.put(static_cast<char>(index));
      for (const uint8_t octet : vector.octets) out.put(static_cast<char>(octet));
      if (!out.flush()) return 1;
      ++written;
    }
  }
  return written > 0 ? 0 : 1;
}

}  // namespace
}  // namespace gstack::asn1::test

int main(int argc, char** argv) {
  if (argc != 3) return 2;
  try {
    return gstack::asn1::test::write_seeds(argv[1], argv[2]);
  } catch (const std::exception& error) {
    std::fprintf(stderr, "write_seeds: %s\n", error.what());
    return 1;
  }
}
