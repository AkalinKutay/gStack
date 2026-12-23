#include "tests/common/asn1/vectors.h"

#include <charconv>
#include <fstream>
#include <sstream>
#include <stdexcept>

namespace gstack::asn1::test {
namespace {

const Codec* find_codec(std::string_view type, std::string_view syntax) {
  for (const std::span<const Codec> codecs :
       {std::span<const Codec>(kRrcCodecs), std::span<const Codec>(kNgapCodecs)}) {
    for (const Codec& codec : codecs) {
      if (codec.type == type && codec.syntax == syntax) return &codec;
    }
  }
  return nullptr;
}

Octets parse_hex(const std::string& hex) {
  if (hex.empty() || hex.size() % 2 != 0) throw std::runtime_error("odd number of hex digits");
  Octets octets(hex.size() / 2);
  for (size_t i = 0; i < octets.size(); ++i) {
    const char* digits = hex.data() + 2 * i;
    const auto [end, error] = std::from_chars(digits, digits + 2, octets[i], 16);
    if (error != std::errc{} || end != digits + 2) throw std::runtime_error("not hex: " + hex);
  }
  return octets;
}

}  // namespace

std::vector<Vector> read_vectors(const std::string& file) {
  std::ifstream in(std::string(GSTACK_VECTORS_DIR) + "/asn1/" + file);
  std::vector<Vector> vectors;
  std::string line;
  while (std::getline(in, line)) {
    std::istringstream fields(line);
    std::string name;
    std::string type;
    std::string syntax;
    std::string hex;
    fields >> name >> type >> syntax >> hex;
    const Codec* codec = find_codec(type, syntax);
    if (codec == nullptr) throw std::runtime_error("no codec for: " + line);
    vectors.push_back({name, codec, parse_hex(hex)});
  }
  if (vectors.empty()) throw std::runtime_error(file + ": missing or empty");
  return vectors;
}

Octets vector_octets(const std::string& name) {
  for (const char* file : {"messages.txt", "later_release.txt"}) {
    for (Vector& vector : read_vectors(file)) {
      if (vector.name == name) return std::move(vector.octets);
    }
  }
  throw std::runtime_error("no vector " + name);
}

}  // namespace gstack::asn1::test
