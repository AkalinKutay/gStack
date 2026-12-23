#pragma once

#include <string>
#include <vector>

#include "core/nas/codec.h"

namespace gstack::core::nas::test {

std::string to_hex(BytesView octets);
// Hex digits, spaces allowed; throws std::invalid_argument
Bytes from_hex(std::string_view hex);

// n octets counting up from first, the content of elements that are handed on as they are
Octets filler(uint8_t first, size_t n);

// Lines of a file in this directory; throws std::runtime_error if it is missing or empty.
std::vector<std::string> read_lines(const std::string& file);

struct Vector {
  std::string name;
  Bytes pdu;
};
// pycrate_vectors.txt, written by gen_vectors.py
std::vector<Vector> read_vectors();

// A decoder with its variant hidden, for tests that run over all messages.
enum class Decoder : uint8_t { uplink_mm, downlink_mm, uplink_sm, downlink_sm };
struct Outcome {
  bool decoded = false;
  DecodeError error;
  std::vector<IgnoredIe> ignored;
  Bytes again;  // the message encoded again
};
Outcome decode(Decoder, BytesView pdu);

}  // namespace gstack::core::nas::test
