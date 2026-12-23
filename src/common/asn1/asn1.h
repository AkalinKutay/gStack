#pragma once

// Owning interface to the code asn1c generates from TS 38.331 (UPER) and TS 38.413 (APER);
// ran-protocols.md 8.3. Message types come from the generated headers, e.g. <rrc_SIB1.h> and
// <ngap_NGAP-PDU.h>. Decoding allocates: none of this runs on RT threads.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <type_traits>
#include <vector>

#include "common/result.h"

struct asn_TYPE_descriptor_s;

namespace gstack::asn1 {

// Defined for every generated type that has a struct of its own. Types that are an alias of long,
// OCTET_STRING_t etc. are not messages and share one C++ type, so they have no descriptor here.
template <class T>
struct TypeTraits;

}  // namespace gstack::asn1

#define GSTACK_ASN1_TYPE(name)                                                               \
  template <>                                                                                \
  struct TypeTraits<::name> {                                                                \
    static const ::asn_TYPE_descriptor_s& descriptor() noexcept { return ::asn_DEF_##name; } \
  };
#include <gstack_asn1_types.inc>
#undef GSTACK_ASN1_TYPE

namespace gstack::asn1 {

// A received value that this release does not define: an ENUMERATED value or a CHOICE alternative
// of a later release, or an INTEGER or a size outside the root of an extensible constraint. The
// message is valid; whether the value can be used is up to the receiver. NGAP treats an unusable
// value by the criticality of its IE (TS 38.413 V17.15.0 10.3.4.2).
struct UnknownValue {
  const void* field;  // address of the value inside the message
  const char* type;   // ASN.1 name, for logs
};
using UnknownValues = std::vector<UnknownValue>;

// Passed to a decoder in place of the list: such a value makes the message fail.
struct RejectUnknown {
  explicit RejectUnknown() = default;
};
inline constexpr RejectUnknown kRejectUnknown{};

template <class Field>
bool is_unknown(const UnknownValues& unknown, const Field& field) {
  for (const UnknownValue& value : unknown) {
    if (value.field == &field) return true;
  }
  return false;
}

namespace detail {

enum class Syntax : uint8_t { uper, aper };

void* allocate(size_t size);
void destroy(const asn_TYPE_descriptor_s& type, void* value) noexcept;
void append(void* list, void* element);
// `unknown` == nullptr rejects unknown values.
Result<void*> decode(Syntax syntax, const asn_TYPE_descriptor_s& type, std::span<const uint8_t> in,
                     UnknownValues* unknown);
Result<size_t> encode(Syntax syntax, const asn_TYPE_descriptor_s& type, const void* value,
                      std::span<uint8_t> out);
Result<void> check(Syntax syntax, const asn_TYPE_descriptor_s& type, const void* value);

template <class T>
struct Destroy {
  void operator()(T* value) const noexcept { destroy(TypeTraits<T>::descriptor(), value); }
};

}  // namespace detail

// Owns a message and everything reachable from it.
template <class T>
using Ptr = std::unique_ptr<T, detail::Destroy<T>>;

namespace detail {

template <class T>
Result<Ptr<T>> decode_as(Syntax syntax, std::span<const uint8_t> in, UnknownValues* unknown) {
  auto value = decode(syntax, TypeTraits<T>::descriptor(), in, unknown);
  if (!value) return value.error();
  return Ptr<T>(static_cast<T*>(value.value()));
}

}  // namespace detail

// Creates an empty message: numbers 0, pointers null, no CHOICE alternative selected.
template <class T>
Ptr<T> make() {
  static_assert(std::is_trivially_default_constructible_v<T>);
  return Ptr<T>(static_cast<T*>(detail::allocate(sizeof(T))));
}

// Creates the value behind an optional field. The message that holds the field owns the value from
// the start, so an early return cannot leak it. For a CHOICE alternative use choose().
template <class T>
T& emplace(T*& field) {
  static_assert(std::is_trivially_default_constructible_v<T>);
  GSTACK_ASSERT(field == nullptr && "the field is already set");
  field = static_cast<T*>(detail::allocate(sizeof(T)));
  return *field;
}

// Selects a CHOICE alternative and returns it, e.g.
//   choose(node, ngap_GlobalRANNodeID_PR_globalGNB_ID, node.choice.globalGNB_ID)
// `present` is set before the value exists: without it the message would not know what to release.
template <class Choice, class Field>
auto& choose(Choice& choice, decltype(Choice::present) present, Field& alternative) {
  GSTACK_ASSERT(choice.present == decltype(Choice::present){} &&
                "an alternative is already chosen");
  const auto* begin = reinterpret_cast<const std::byte*>(&choice.choice);
  const auto* field = reinterpret_cast<const std::byte*>(&alternative);
  GSTACK_ASSERT(field >= begin && field < begin + sizeof(choice.choice) && "not of this CHOICE");
  choice.present = present;
  if constexpr (std::is_pointer_v<Field>) {
    return emplace(alternative);
  } else {
    return alternative;
  }
}

// Appends an empty element to a SEQUENCE OF.
template <class SequenceOf>
auto& append(SequenceOf& sequence) {
  using T = std::remove_pointer_t<std::remove_pointer_t<decltype(sequence.list.array)>>;
  static_assert(std::is_trivially_default_constructible_v<T>);
  auto* element = static_cast<T*>(detail::allocate(sizeof(T)));
  detail::append(&sequence.list, element);
  return *element;
}

// Decodes an RRC message and checks its constraints. Octets behind the message are ignored: they
// are padding (TS 38.331 V17.18.0 8.5) or a non-critical extension of a later release (A.3.3).
// `unknown` receives the values that this release does not define; an unknown CHOICE alternative
// has present == 0, an unknown ENUMERATED value matches no enumerator. The contents of an
// OCTET STRING (CONTAINING ...) are checked, but report their unknown values when they are decoded.
template <class T>
Result<Ptr<T>> decode_uper(std::span<const uint8_t> in, UnknownValues& unknown) {
  return detail::decode_as<T>(detail::Syntax::uper, in, &unknown);
}

// The same, but a value that the list would receive is Errc::parse_error.
template <class T>
Result<Ptr<T>> decode_uper(std::span<const uint8_t> in, RejectUnknown /*unknown*/) {
  return detail::decode_as<T>(detail::Syntax::uper, in, nullptr);
}

// Decodes an NGAP message like decode_uper(), but the message must fill the input: NGAP extends
// messages with new IEs only. An unknown IE is kept with present == ..._PR_asn1cUnknown; it is
// neither reported nor rejected.
// Errc::unsupported: an NGAP PDU of an unknown procedure; ngap_envelope.h reads what the answer
// needs. Errc::parse_error: anything else.
template <class T>
Result<Ptr<T>> decode_aper(std::span<const uint8_t> in, UnknownValues& unknown) {
  return detail::decode_as<T>(detail::Syntax::aper, in, &unknown);
}

template <class T>
Result<Ptr<T>> decode_aper(std::span<const uint8_t> in, RejectUnknown /*unknown*/) {
  return detail::decode_as<T>(detail::Syntax::aper, in, nullptr);
}

// Checks the constraints, encodes into `out` and returns the length in octets. Errc::no_resource:
// `out` is too small. Errc::invalid_argument: the message violates its definition.
template <class T>
Result<size_t> encode_uper(const T& message, std::span<uint8_t> out) {
  return detail::encode(detail::Syntax::uper, TypeTraits<T>::descriptor(), &message, out);
}

template <class T>
Result<size_t> encode_aper(const T& message, std::span<uint8_t> out) {
  return detail::encode(detail::Syntax::aper, TypeTraits<T>::descriptor(), &message, out);
}

// Checks mandatory fields, value ranges and sizes, also inside OCTET STRING (CONTAINING ...).
template <class T>
Result<void> check_uper(const T& message) {
  return detail::check(detail::Syntax::uper, TypeTraits<T>::descriptor(), &message);
}

template <class T>
Result<void> check_aper(const T& message) {
  return detail::check(detail::Syntax::aper, TypeTraits<T>::descriptor(), &message);
}

}  // namespace gstack::asn1
