// Writes the messages of tests/core/nas as fuzz inputs: write_seeds <directory>

#include <cstdio>
#include <exception>
#include <fstream>

#include "tests/core/nas/support.h"

namespace gstack::core::nas::test {
namespace {

int write_seeds(const std::string& directory) {
  for (const Vector& vector : read_vectors()) {
    for (const char decoder : {'\0', '\1', '\2', '\3'}) {
      if (!decode(static_cast<Decoder>(decoder), vector.pdu).decoded) {
        continue;
      }
      std::ofstream out(directory + "/" + vector.name + "_" + std::to_string(decoder),
                        std::ios::binary);
      out.put(decoder);
      for (const uint8_t octet : vector.pdu) {
        out.put(static_cast<char>(octet));
      }
      if (!out.flush()) {
        return 1;
      }
    }
  }
  return 0;
}

}  // namespace
}  // namespace gstack::core::nas::test

int main(int argc, char** argv) {
  if (argc != 2) {
    return 2;
  }
  try {
    return gstack::core::nas::test::write_seeds(argv[1]);
  } catch (const std::exception& error) {
    std::fprintf(stderr, "write_seeds: %s\n", error.what());
    return 1;
  }
}
