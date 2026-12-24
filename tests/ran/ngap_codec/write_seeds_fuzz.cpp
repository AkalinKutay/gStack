#include <fstream>
#include <iostream>

#include "tests/ran/ngap_codec/support.h"

// Writes the messages of the AMF in tests/vectors/ngap as seeds of ran_ngap_codec_fuzz.
int main(int argc, char** argv) {
  using namespace gstack::ran::ngap::test;
  if (argc != 2) {
    std::cerr << "usage: " << argv[0] << " <corpus directory>\n";
    return 2;
  }
  size_t number = 0;
  for (const char* file : {"downlink.txt", "criticality.txt"}) {
    for (const auto& fields : read_lines(file)) {
      const auto octets = parse_hex(fields.back());
      std::ofstream out(std::string(argv[1]) + "/seed_" + std::to_string(number++),
                        std::ios::binary);
      out.write(reinterpret_cast<const char*>(octets.data()),
                static_cast<std::streamsize>(octets.size()));
      if (!out) return 1;
    }
  }
  return 0;
}
