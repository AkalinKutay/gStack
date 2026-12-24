#pragma once

#include <BIT_STRING.h>
#include <OCTET_STRING.h>
#include <rrc_MCC.h>
#include <rrc_PDSCH-TimeDomainResourceAllocation.h>
#include <rrc_PLMN-Identity.h>
#include <rrc_PUSCH-TimeDomainResourceAllocation.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

#include "common/asn1/asn1.h"
#include "common/result.h"
#include "ran/api/ngap.h"
#include "ran/api/types.h"

// Reading and filling the structures that asn1c generates. Only for rrc/codec.
namespace gstack::ran::rrc {

// A PDCP SDU carries one RRC message, TS 38.323 V17.5.0 4.3.1.
inline constexpr size_t kMaxRrcOctets = 9000;

// The first value that RRC cannot express, so that filling a message needs no check at every
// field. The message must not be sent if there is one.
class Faults {
 public:
  void report(std::string_view field, std::string_view reason) {
    if (first_.empty()) first_.append(field).append(": ").append(reason);
  }
  Result<void> result() const {
    if (first_.empty()) return {};
    return Error{Errc::invalid_argument, first_};
  }
  explicit operator bool() const noexcept { return !first_.empty(); }

 private:
  std::string first_;
};

// Marks a place of an ENUMERATED or CHOICE that no value of ours stands for.
inline constexpr uint32_t kUnused = 0xFFFFFFFE;

// The value of an ENUMERATED: `values` has our values in its order.
template <size_t N>
long enumerated(std::string_view field, const std::array<uint32_t, N>& values, uint32_t value,
                Faults& faults) {
  for (size_t i = 0; i < N; ++i) {
    if (values[i] == value && value != kUnused) return static_cast<long>(i);
  }
  faults.report(field, "no such value: " + std::to_string(value));
  return 0;
}

// ... PeriodicityAndOffset: a CHOICE with one alternative per period, all of them `long` or, for a
// period of 1, NULL.
template <class Choice, size_t N>
void set_period(std::string_view field, Choice& choice, const std::array<uint32_t, N>& periods,
                uint32_t period, uint32_t offset, Faults& faults) {
  const long index = enumerated(field, periods, period, faults);
  if (offset >= period) faults.report(field, "the offset is not below the period");
  static_assert(sizeof(choice.choice) == sizeof(long));
  const long value = offset;
  std::memcpy(&choice.choice, &value, sizeof(value));
  choice.present = static_cast<decltype(choice.present)>(index + 1);  // 0: nothing
}

template <class T>
void set(T*& field, std::type_identity_t<T> value) {
  asn1::emplace(field) = value;
}
inline void set(long& field, long value) { field = value; }

inline void set_octets(OCTET_STRING_t& field, std::span<const uint8_t> octets) {
  field.buf = static_cast<uint8_t*>(asn1::detail::allocate(octets.size() + 1));
  field.size = octets.size();
  if (!octets.empty()) std::memcpy(field.buf, octets.data(), octets.size());
}
inline std::span<const uint8_t> octets_of(const OCTET_STRING_t& field) {
  return {field.buf, field.size};
}
inline Bytes to_bytes(const OCTET_STRING_t& field) {
  const std::span<const uint8_t> octets = octets_of(field);
  return {octets.begin(), octets.end()};
}

// The first bit of the string is the most significant of the n_bits of `value`.
inline void set_bits(BIT_STRING_t& field, uint64_t value, unsigned n_bits) {
  GSTACK_ASSERT(n_bits > 0 && n_bits < 64 && value >> n_bits == 0);
  field.size = (n_bits + 7) / 8;
  field.bits_unused = static_cast<int>(8 * field.size - n_bits);
  field.buf = static_cast<uint8_t*>(asn1::detail::allocate(field.size));
  value <<= field.bits_unused;
  for (size_t i = field.size; i-- > 0; value >>= 8) field.buf[i] = static_cast<uint8_t>(value);
}
inline uint64_t bits_of(const BIT_STRING_t& field) {
  uint64_t value = 0;
  for (size_t i = 0; i < field.size; ++i) value = value << 8 | field.buf[i];
  return value >> field.bits_unused;
}

// SetupRelease { ... }: setup() returns the contents, release() takes the configuration back.
template <class SetupRelease>
auto& setup(SetupRelease*& field) {
  auto& choice = asn1::emplace(field);
  return asn1::choose(choice, static_cast<decltype(choice.present)>(2), choice.choice.setup);
}
template <class SetupRelease>
void release(SetupRelease*& field) {
  auto& choice = asn1::emplace(field);
  choice.present = static_cast<decltype(choice.present)>(1);
}

// The elements of a received SEQUENCE OF
template <class SequenceOf>
auto items(const SequenceOf& sequence) {
  return std::span(sequence.list.array, static_cast<size_t>(sequence.list.count));
}

template <class T>
Result<Bytes> to_octets(const T& message, size_t max_octets = kMaxRrcOctets) {
  Bytes octets(max_octets);
  const Result<size_t> size = asn1::encode_uper(message, octets);
  if (!size) return size.error();
  octets.resize(size.value());
  return octets;
}
// Encodes a finished message unless something in it was wrong.
template <class T>
Result<Bytes> to_octets(const T& message, const Faults& faults, size_t max_octets = kMaxRrcOctets) {
  if (faults) return faults.result().error();
  return to_octets(message, max_octets);
}

// OCTET STRING (CONTAINING T)
template <class T>
void set_container(OCTET_STRING_t& field, const T& contents, Faults& faults) {
  const Result<Bytes> octets = to_octets(contents);
  if (!octets) {
    faults.report("container", octets.error().message);
    return;
  }
  set_octets(field, octets.value());
}

inline void set_plmn(rrc_PLMN_Identity_t& field, const Plmn& plmn) {
  auto& mcc = asn1::emplace(field.mcc);
  for (const int divisor : {100, 10, 1}) asn1::append(mcc) = plmn.mcc / divisor % 10;
  if (plmn.mnc_digits == 3) asn1::append(field.mnc) = plmn.mnc / 100 % 10;
  asn1::append(field.mnc) = plmn.mnc / 10 % 10;
  asn1::append(field.mnc) = plmn.mnc % 10;
}

// 5G-S-TMSI, 48 bits: AMF set, AMF pointer, 5G-TMSI (TS 23.003 V17.11.0 2.11)
constexpr uint64_t s_tmsi_bits(const FiveGSTmsi& tmsi) noexcept {
  return uint64_t{tmsi.amf_set} << 38 | uint64_t{tmsi.amf_pointer} << 32 | tmsi.tmsi;
}

// SLIV of TS 38.214 V17.16.0 5.1.2.1 and 6.1.2.1
constexpr long start_and_length(const TimeAlloc& alloc) noexcept {
  const int start = alloc.start_symbol;
  const int length = alloc.n_symbols;
  return length - 1 <= 7 ? 14 * (length - 1) + start : 14 * (14 - length + 1) + (14 - 1 - start);
}
// The lists of PDSCH and PUSCH differ in the name of the slot offset and in what its absence means:
// K0 = 0, but for K2 a value that depends on the subcarrier spacing. So K2 is always there.
template <class List, class Item>
void set_time_allocs(std::string_view field, List& list, long* Item::*slot_offset,
                     std::span<const TimeAlloc> allocs, Faults& faults) {
  for (const TimeAlloc& alloc : allocs) {
    if (alloc.n_symbols == 0 || alloc.start_symbol + alloc.n_symbols > 14) {
      faults.report(field, "a time allocation leaves the slot");
      return;
    }
    Item& item = asn1::append(list);
    const bool implied =
        std::is_same_v<Item, rrc_PDSCH_TimeDomainResourceAllocation> && alloc.k == 0;
    if (!implied) set(item.*slot_offset, alloc.k);
    item.startSymbolAndLength = start_and_length(alloc);  // mappingType is typeA, 0
  }
}

}  // namespace gstack::ran::rrc
