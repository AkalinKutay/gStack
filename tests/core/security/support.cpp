#include "tests/core/security/support.h"

#include <fstream>
#include <sstream>

namespace gstack::core::test {

Bytes from_hex(std::string_view hex) {
  const auto digit = [](char c) {
    const size_t value = std::string_view("0123456789abcdef").find(c);
    EXPECT_NE(value, std::string_view::npos) << "not a hexadecimal digit: " << c;
    return static_cast<unsigned>(value);
  };
  EXPECT_EQ(hex.size() % 2, 0U);
  Bytes octets(hex.size() / 2);
  for (size_t i = 0; i < octets.size(); ++i) {
    octets[i] = static_cast<uint8_t>(digit(hex[2 * i]) << 4 | digit(hex[2 * i + 1]));
  }
  return octets;
}

Bytes operator+(const Bytes& a, const Bytes& b) {
  Bytes both = a;
  both.insert(both.end(), b.begin(), b.end());
  return both;
}

std::vector<Vector> vectors(std::string_view kind) {
  std::ifstream file(GSTACK_SECURITY_VECTORS);
  EXPECT_TRUE(file) << "cannot read " GSTACK_SECURITY_VECTORS;
  std::vector<Vector> found;
  for (std::string line; std::getline(file, line);) {
    std::istringstream words(line);
    std::string word;
    words >> word;
    if (word != kind) {
      continue;
    }
    Vector& vector = found.emplace_back();
    words >> vector.source;
    while (words >> word) {
      const size_t equals = word.find('=');
      EXPECT_NE(equals, std::string::npos) << line;
      vector.fields[word.substr(0, equals)] = from_hex(std::string_view(word).substr(equals + 1));
    }
  }
  return found;
}

}  // namespace gstack::core::test
