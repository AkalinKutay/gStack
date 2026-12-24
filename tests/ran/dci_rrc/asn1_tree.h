#pragma once

#include <cstdint>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "common/asn1/asn1.h"

// A decoded RRC message as a tree with the field names of TS 38.331. A test can so look for a
// parameter by the name that another specification gives it, whatever the generated types are.
namespace gstack::ran::test {

struct Node {
  std::string name;             // of the field; of an element of a list its index
  long number = 0;              // INTEGER, BOOLEAN
  std::string word;             // ENUMERATED: the name of the value
  std::vector<uint8_t> octets;  // OCTET STRING
  std::vector<Node> children;   // of a CHOICE the one alternative, of a list its elements
  mutable bool read = false;    // find() has met it

  // path: names with '/' between them. nullptr: absent.
  const Node* find(std::string_view path) const;
};

// The fields of an extension group are those of the type around it.
Node make_tree(const asn_TYPE_descriptor_s& type, const void* message);

// Throws std::runtime_error if the message does not decode.
template <class Message>
Node decode_tree(std::span<const uint8_t> octets) {
  const auto message = asn1::decode_uper<Message>(octets, asn1::kRejectUnknown);
  if (!message) throw std::runtime_error(message.error().message);
  return make_tree(asn1::TypeTraits<Message>::descriptor(), message.value().get());
}

}  // namespace gstack::ran::test
