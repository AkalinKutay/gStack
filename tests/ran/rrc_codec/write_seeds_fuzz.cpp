// Writes the messages of tests/vectors/rrc/uplink.txt as fuzz inputs:
//   rrc_codec_seeds <uplink.txt> <directory>

#include <cstdio>
#include <exception>
#include <fstream>
#include <map>
#include <sstream>
#include <string>

namespace {

int write_seeds(const std::string& vectors, const std::string& directory) {
  const std::map<std::string, char> decoders = {{"UL-CCCH-Message", 0},
                                                {"UL-DCCH-Message", 1},
                                                {"UE-NR-Capability", 2},
                                                {"UERadioAccessCapabilityInformation", 3}};
  std::ifstream in(vectors);
  std::string line;
  int written = 0;
  while (std::getline(in, line)) {
    std::istringstream fields(line);
    std::string name;
    std::string type;
    std::string hex;
    fields >> name >> type >> hex;
    std::ofstream out(directory + "/" + name, std::ios::binary);
    out.put(decoders.at(type));
    for (size_t i = 0; i + 1 < hex.size(); i += 2) {
      out.put(static_cast<char>(std::stoi(hex.substr(i, 2), nullptr, 16)));
    }
    if (!out.flush()) return 1;
    ++written;
  }
  return written > 0 ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 3) return 2;
  try {
    return write_seeds(argv[1], argv[2]);
  } catch (const std::exception& error) {
    std::fprintf(stderr, "write_seeds: %s\n", error.what());
    return 1;
  }
}
