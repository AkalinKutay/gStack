#include "common/asn1/asn1.h"

#include <aper_decoder.h>
#include <aper_encoder.h>
#include <asn_SEQUENCE_OF.h>
#include <asn_application.h>
#include <constraints.h>
#include <ngap_NGAP-PDU.h>
#include <uper_decoder.h>
#include <uper_encoder.h>

#include <algorithm>
#include <array>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <string>

#include "common/asn1/ngap_envelope.h"

namespace gstack::asn1::detail {
namespace {

// The syntax-less asn_check_constraints() decodes OCTET STRING (CONTAINING ...) with the wrong
// rules and rejects valid messages (ran-protocols.md 8.3).
asn_transfer_syntax constraint_syntax(Syntax syntax) noexcept {
  return syntax == Syntax::uper ? ATS_UNALIGNED_CANONICAL_PER : ATS_ALIGNED_CANONICAL_PER;
}

Error error(Errc code, const asn_TYPE_descriptor_t& type, const char* what) {
  return Error{code, std::string(type.name) + ": " + what};
}

struct Received {
  UnknownValues* unknown = nullptr;
  bool rejected = false;
  std::array<char, 256> violation{};
};

// asn1c calls it for every unknown value and for the violation that ends the check.
[[gnu::format(printf, 4, 5)]] void on_received(void* key, const asn_TYPE_descriptor_t* type,
                                               const void* value, const char* format,
                                               ...) noexcept {
  auto& received = *static_cast<Received*>(key);
  if (format == asn_unknown_value_note) {
    if (received.unknown != nullptr) {
      received.unknown->push_back({value, type->name});
    } else {
      received.rejected = true;
      std::snprintf(received.violation.data(), received.violation.size(), "unknown value of %s",
                    type->name);
    }
    return;
  }
  va_list arguments;
  va_start(arguments, format);
  std::vsnprintf(received.violation.data(), received.violation.size(), format, arguments);
  va_end(arguments);
}

struct Output {
  std::span<uint8_t> free;
  bool overflow = false;
};

int write_output(const void* data, size_t size, void* key) {
  auto& output = *static_cast<Output*>(key);
  if (size > output.free.size()) {
    output.overflow = true;
    return -1;
  }
  std::copy_n(static_cast<const uint8_t*>(data), size, output.free.begin());
  output.free = output.free.subspan(size);
  return 0;
}

}  // namespace

// asn1c releases members with free(), so everything in a message comes from calloc().
void* allocate(size_t size) {
  void* memory = std::calloc(1, size);
  if (memory == nullptr) throw std::bad_alloc();
  return memory;
}

void destroy(const asn_TYPE_descriptor_t& type, void* value) noexcept {
  ASN_STRUCT_FREE(type, value);
}

void append(void* list, void* element) {
  if (asn_sequence_add(list, element) != 0) {
    std::free(element);
    throw std::bad_alloc();
  }
}

Result<void> check(Syntax syntax, const asn_TYPE_descriptor_t& type, const void* value) {
  std::array<char, 256> detail{};
  size_t length = detail.size();
  if (asn_check_constraints_with_syntax(&type, value, constraint_syntax(syntax), detail.data(),
                                        &length) != 0) {
    return error(Errc::invalid_argument, type, detail.data());
  }
  return {};
}

Result<void*> decode(Syntax syntax, const asn_TYPE_descriptor_t& type, std::span<const uint8_t> in,
                     UnknownValues* unknown) {
  if (unknown != nullptr) unknown->clear();
  void* value = nullptr;
  const asn_dec_rval_t result =
      syntax == Syntax::uper ? uper_decode_complete(nullptr, &type, &value, in.data(), in.size())
                             : aper_decode_complete(nullptr, &type, &value, in.data(), in.size());
  if (result.code != RC_OK) {
    destroy(type, value);
    if (&type == &asn_DEF_ngap_NGAP_PDU && is_unknown_ngap_procedure(in)) {
      return error(Errc::unsupported, type, "unknown procedure");
    }
    return error(Errc::parse_error, type,
                 result.code == RC_WMORE ? "encoding is truncated" : "encoding is malformed");
  }
  if (syntax == Syntax::aper && result.consumed != in.size()) {
    destroy(type, value);
    return error(Errc::parse_error, type, "octets behind the message");
  }
  Received received{unknown};
  const int violated = asn_check_received_constraints(&type, value, constraint_syntax(syntax),
                                                      on_received, &received);
  if (violated != 0 || received.rejected) {
    destroy(type, value);
    if (unknown != nullptr) unknown->clear();
    return error(Errc::parse_error, type, received.violation.data());
  }
  return value;
}

Result<size_t> encode(Syntax syntax, const asn_TYPE_descriptor_t& type, const void* value,
                      std::span<uint8_t> out) {
  if (const auto valid = check(syntax, type, value); !valid) return valid.error();
  Output output{out};
  const asn_enc_rval_t result = syntax == Syntax::uper
                                    ? uper_encode(&type, nullptr, value, write_output, &output)
                                    : aper_encode(&type, nullptr, value, write_output, &output);
  // A complete encoding has at least one octet (X.691, 11.1).
  constexpr uint8_t kEmpty = 0;
  if (result.encoded == 0) write_output(&kEmpty, 1, &output);
  if (output.overflow) return error(Errc::no_resource, type, "output buffer is too small");
  if (result.encoded < 0) {
    const char* failed = result.failed_type != nullptr ? result.failed_type->name : "message";
    return error(Errc::invalid_argument, type, (std::string("cannot encode ") + failed).c_str());
  }
  return out.size() - output.free.size();
}

}  // namespace gstack::asn1::detail
