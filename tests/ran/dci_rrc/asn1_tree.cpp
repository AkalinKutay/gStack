#include "tests/ran/dci_rrc/asn1_tree.h"

#include <BOOLEAN.h>
#include <NativeEnumerated.h>
#include <NativeInteger.h>
#include <OCTET_STRING.h>
#include <asn_SEQUENCE_OF.h>
#include <constr_CHOICE.h>
#include <constr_SEQUENCE.h>
#include <constr_SEQUENCE_OF.h>

#include <cstddef>
#include <cstring>
#include <utility>

namespace gstack::ran::test {
namespace {

Node node_of(std::string name, const asn_TYPE_descriptor_t& type, const void* value);

// nullptr: an optional member that is absent
const void* value_of(const asn_TYPE_member_t& member, const void* parent) {
  const auto* const place = static_cast<const std::byte*>(parent) + member.memb_offset;
  if ((member.flags & ATF_POINTER) == 0) return place;
  const void* value = nullptr;
  std::memcpy(&value, place, sizeof(value));
  return value;
}

void add_members(std::vector<Node>& nodes, const asn_TYPE_descriptor_t& type, const void* value) {
  for (unsigned i = 0; i < type.elements_count; ++i) {
    const asn_TYPE_member_t& member = type.elements[i];
    const void* const field = value_of(member, value);
    if (field == nullptr) continue;
    if ((member.flags & ATF_EXTENSION_GROUP) != 0) {
      add_members(nodes, *member.type, field);
    } else {
      nodes.push_back(node_of(member.name, *member.type, field));
    }
  }
}

std::vector<Node> chosen(const asn_TYPE_descriptor_t& type, const void* value) {
  const auto& specifics = *static_cast<const asn_CHOICE_specifics_t*>(type.specifics);
  unsigned present = 0;  // counts from 1
  static_assert(sizeof(present) == sizeof(int));
  if (specifics.pres_size != sizeof(present)) throw std::runtime_error("size of a CHOICE tag");
  std::memcpy(&present, static_cast<const std::byte*>(value) + specifics.pres_offset,
              sizeof(present));
  if (present == 0 || present > type.elements_count) throw std::runtime_error("an empty CHOICE");
  const asn_TYPE_member_t& member = type.elements[present - 1];
  return {node_of(member.name, *member.type, value_of(member, value))};
}

std::vector<Node> elements(const asn_TYPE_descriptor_t& type, const void* value) {
  const auto& list = *static_cast<const asn_anonymous_sequence_*>(value);
  std::vector<Node> nodes;
  nodes.reserve(static_cast<size_t>(list.count));
  for (int i = 0; i < list.count; ++i) {
    nodes.push_back(node_of(std::to_string(i), *type.elements[0].type, list.array[i]));
  }
  return nodes;
}

std::string name_of_value(const asn_TYPE_descriptor_t& type, long value) {
  const auto& specifics = *static_cast<const asn_INTEGER_specifics_t*>(type.specifics);
  for (int i = 0; i < specifics.map_count; ++i) {
    const asn_INTEGER_enum_map_t& entry = specifics.value2enum[i];
    if (entry.nat_value == value) return {entry.enum_name, entry.enum_len};
  }
  throw std::runtime_error(std::string("a value that is not in ") + type.name);
}

std::vector<Node> members(const asn_TYPE_descriptor_t& type, const void* value) {
  std::vector<Node> nodes;
  add_members(nodes, type, value);
  return nodes;
}

Node node_of(std::string name, const asn_TYPE_descriptor_t& type, const void* value) {
  if (value == nullptr) throw std::runtime_error(name + ": no value");
  long number = 0;
  std::string word;
  std::vector<uint8_t> octets;
  std::vector<Node> children;
  if (type.op == &asn_OP_SEQUENCE) {
    children = members(type, value);
  } else if (type.op == &asn_OP_CHOICE) {
    children = chosen(type, value);
  } else if (type.op == &asn_OP_SEQUENCE_OF) {
    children = elements(type, value);
  } else if (type.op == &asn_OP_NativeEnumerated) {
    word = name_of_value(type, *static_cast<const long*>(value));
  } else if (type.op == &asn_OP_NativeInteger) {
    number = *static_cast<const long*>(value);
  } else if (type.op == &asn_OP_BOOLEAN) {
    number = *static_cast<const BOOLEAN_t*>(value) != 0 ? 1 : 0;
  } else if (type.op == &asn_OP_OCTET_STRING) {
    const auto& string = *static_cast<const OCTET_STRING_t*>(value);
    octets = {string.buf, string.buf + string.size};
  }
  return {.name = std::move(name),
          .number = number,
          .word = std::move(word),
          .octets = std::move(octets),
          .children = std::move(children)};
}

}  // namespace

const Node* Node::find(std::string_view path) const {
  const size_t end = path.find('/');
  const std::string_view first = path.substr(0, end);
  for (const Node& child : children) {
    if (child.name != first) continue;
    child.read = true;
    return end == std::string_view::npos ? &child : child.find(path.substr(end + 1));
  }
  return nullptr;
}

Node make_tree(const asn_TYPE_descriptor_t& type, const void* message) {
  return node_of(type.name, type, message);
}

}  // namespace gstack::ran::test
