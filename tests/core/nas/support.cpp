#include "tests/core/nas/support.h"

#include <charconv>
#include <fstream>
#include <numeric>
#include <stdexcept>

namespace gstack::core::nas::test {

std::string to_hex(BytesView octets) {
  constexpr std::string_view kDigits = "0123456789abcdef";
  std::string hex;
  for (const uint8_t octet : octets) {
    hex.push_back(kDigits[octet >> 4]);
    hex.push_back(kDigits[octet & 0xF]);
  }
  return hex;
}

Bytes from_hex(std::string_view hex) {
  std::string digits;
  for (const char c : hex) {
    if (c != ' ') {
      digits.push_back(c);
    }
  }
  Bytes octets(digits.size() / 2);
  for (size_t i = 0; i < octets.size(); ++i) {
    const char* const first = digits.data() + 2 * i;
    const auto [end, error] = std::from_chars(first, first + 2, octets[i], 16);
    if (error != std::errc{} || end != first + 2) {
      throw std::invalid_argument("not hex: " + digits);
    }
  }
  if (digits.size() % 2 != 0) {
    throw std::invalid_argument("odd number of digits: " + digits);
  }
  return octets;
}

Octets filler(uint8_t first, size_t n) {
  static const Bytes kCount = [] {
    Bytes count(1024);
    std::iota(count.begin(), count.end(), uint8_t{0});
    return count;
  }();
  return BytesView(kCount).subspan(first, n);
}

std::vector<std::string> read_lines(const std::string& file) {
  std::ifstream in(std::string(GSTACK_NAS_TEST_DIR) + "/" + file);
  std::vector<std::string> lines;
  for (std::string line; std::getline(in, line);) {
    lines.push_back(line);
  }
  if (lines.empty()) {
    throw std::runtime_error(file + ": missing or empty");
  }
  return lines;
}

std::vector<Vector> read_vectors() {
  std::vector<Vector> vectors;
  for (const std::string& line : read_lines("pycrate_vectors.txt")) {
    const size_t space = line.find(' ');
    vectors.push_back({line.substr(0, space), from_hex(line.substr(space + 1))});
  }
  return vectors;
}

namespace {

template <class Message>
Outcome outcome(const Decoded<Message>& decoded) {
  Outcome out{decoded.message.has_value(),
              decoded.error,
              {decoded.ignored.begin(), decoded.ignored.end()},
              {}};
  if (decoded) {
    std::visit(
        [&](const auto& message) {
          const Result<void> encoded = append(message, out.again);
          if (!encoded) {
            throw std::runtime_error("decoded message has no coding: " + encoded.error().message);
          }
        },
        *decoded.message);
  }
  return out;
}

}  // namespace

Outcome decode(Decoder decoder, BytesView pdu) {
  switch (decoder) {
    case Decoder::uplink_mm:
      return outcome(decode_uplink_mm(pdu));
    case Decoder::downlink_mm:
      return outcome(decode_downlink_mm(pdu));
    case Decoder::uplink_sm:
      return outcome(decode_uplink_sm(pdu));
    case Decoder::downlink_sm:
      return outcome(decode_downlink_sm(pdu));
  }
  throw std::invalid_argument("decoder");
}

}  // namespace gstack::core::nas::test
