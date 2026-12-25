#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <ostream>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

// NGAP messages for the test's AMF, put together by hand after TS 38.413 V17.15.0 9.4 and the
// aligned PER of X.691. Nothing here comes from src/ran/ngap/codec; wire_test.cpp compares it with
// messages of pycrate.
namespace gstack::ran::ngap::test {

using Octets = std::vector<uint8_t>;

inline constexpr size_t k16K = 16384;

class Per {
 public:
  Per& bits(uint64_t value, unsigned count) {
    for (unsigned i = count; i-- > 0;) {
      if (used_ % 8 == 0) octets_.push_back(0);
      const auto bit = static_cast<unsigned>(value >> i) & 1U;
      octets_.back() = static_cast<uint8_t>(octets_.back() | bit << (7 - used_ % 8));
      ++used_;
    }
    return *this;
  }
  Per& octets(std::span<const uint8_t> in) {  // aligned
    octets_.insert(octets_.end(), in.begin(), in.end());
    used_ = 8 * octets_.size();
    return *this;
  }
  Per& octets(std::initializer_list<uint8_t> in) {
    return octets(std::span(in.begin(), in.size()));
  }
  Per& number(uint64_t value, unsigned count) {  // aligned, of `count` octets
    used_ = 8 * octets_.size();
    return bits(value, 8 * count);
  }
  Per& length(size_t value) {  // X.691 11.9, below 16K
    return value < 128 ? number(value, 1) : number(0x8000 | value, 2);
  }
  Per& string(std::span<const uint8_t> in) {
    while (in.size() >= k16K) {  // fragments of up to four times 16K
      const size_t count = std::min<size_t>(in.size() / k16K, 4);
      number(0xC0 | count, 1).octets(in.first(count * k16K));
      in = in.subspan(count * k16K);
    }
    return length(in.size()).octets(in);
  }
  const Octets& done() const { return octets_; }

 private:
  Octets octets_;
  size_t used_ = 0;
};

// --- Messages ---------------------------------------------------------------------------------

inline constexpr uint8_t kInitiating = 0x00, kSuccessful = 0x20, kUnsuccessful = 0x40;
inline constexpr uint8_t kReject = 0x00, kIgnore = 0x40, kNotify = 0x80;

struct Ie {
  unsigned id;
  uint8_t criticality;
  Octets value;
  bool operator==(const Ie&) const = default;
};
struct Pdu {
  uint8_t type;
  uint8_t procedure;
  uint8_t criticality;
  std::vector<Ie> ies;
  bool operator==(const Pdu&) const = default;

  Octets value(unsigned id) const {  // empty: there is no such IE
    for (const Ie& ie : ies) {
      if (ie.id == id) return ie.value;
    }
    return {};
  }
};

inline Octets build(const Pdu& pdu) {
  Per message;
  message.octets({0x00}).number(pdu.ies.size(), 2);
  for (const Ie& ie : pdu.ies) {
    message.number(ie.id, 2).octets({ie.criticality}).string(ie.value);
  }
  return Per().octets({pdu.type, pdu.procedure, pdu.criticality}).string(message.done()).done();
}

// Reads whole octets; past the end it reads zeros and `good` becomes false.
class Reader {
 public:
  explicit Reader(std::span<const uint8_t> in) : in_(in) {}
  unsigned number(unsigned count) {
    unsigned value = 0;
    for (; count > 0; --count) {
      good = good && !in_.empty();
      value = value << 8 | (good ? in_.front() : 0U);
      if (good) in_ = in_.subspan(1);
    }
    return value;
  }
  uint8_t octet() { return static_cast<uint8_t>(number(1)); }
  Octets string() {  // the inverse of Per::string()
    Octets out;
    for (;;) {
      const unsigned first = number(1);
      const bool fragment = first >= 0xC0;
      const size_t size = fragment      ? (first & 0x3F) * k16K
                          : first < 128 ? first
                                        : (first & 0x3F) << 8 | number(1);
      good = good && size <= in_.size();
      if (!good) return {};
      out.insert(out.end(), in_.begin(), in_.begin() + static_cast<std::ptrdiff_t>(size));
      in_ = in_.subspan(size);
      if (!fragment) return out;
    }
  }
  bool at_end() const { return good && in_.empty(); }

  bool good = true;

 private:
  std::span<const uint8_t> in_;
};

// The inverse of build(); nullopt if the octets are not one such message.
inline std::optional<Pdu> parse(std::span<const uint8_t> in) {
  Reader outer(in);
  const uint8_t type = outer.octet(), procedure = outer.octet(), criticality = outer.octet();
  const Octets contents = outer.string();
  Reader message(contents);
  if (!outer.at_end() || message.number(1) != 0) return std::nullopt;
  std::vector<Ie> ies;
  for (unsigned left = message.number(2); message.good && left > 0; --left) {
    const unsigned id = message.number(2);
    const uint8_t of_ie = message.octet();
    ies.push_back({id, of_ie, message.string()});
  }
  if (!message.at_end()) return std::nullopt;
  return Pdu{type, procedure, criticality, std::move(ies)};
}

// For the messages of failed expectations
inline void PrintTo(const Pdu& pdu, std::ostream* out) {
  const auto hex = [&](unsigned value) {
    constexpr std::string_view kDigits = "0123456789abcdef";
    *out << kDigits[value >> 4 & 0xF] << kDigits[value & 0xF];
  };
  hex(pdu.type);
  *out << " procedure " << unsigned{pdu.procedure} << " criticality ";
  hex(pdu.criticality);
  for (const Ie& ie : pdu.ies) {
    *out << "\n    " << ie.id << ' ';
    hex(ie.criticality);
    *out << ' ';
    for (const uint8_t octet : ie.value) hex(octet);
  }
}

// --- Values (9.4.5) ---------------------------------------------------------------------------

// INTEGER with a length of `bits` in front of its octets
inline void put_integer(Per& out, uint64_t value, unsigned bits) {
  unsigned octets = 1;
  while (octets < 8 && value >> (8 * octets) != 0) ++octets;
  out.bits(octets - 1, bits).number(value, octets);
}
inline void put_amf_id(Per& out, uint64_t id) { put_integer(out, id, 3); }  // up to 5 octets
inline void put_ran_id(Per& out, uint32_t id) { put_integer(out, id, 2); }  // up to 4 octets
inline Octets amf_id(uint64_t id) {
  Per out;
  put_amf_id(out, id);
  return out.done();
}
inline Octets ran_id(uint32_t id) {
  Per out;
  put_ran_id(out, id);
  return out.done();
}
inline Octets nas(const Octets& message) { return Per().string(message).done(); }

// Cause: index in the CHOICE, then the ENUMERATED with its extension bit
struct Cause {
  unsigned group, value;
};
inline void put(Per& out, Cause cause) {
  constexpr unsigned kBits[] = {6, 1, 2, 3, 3};
  out.bits(cause.group, 3).bits(0, 1).bits(cause.value, kBits[cause.group]);
}
inline Octets cause(Cause value) {
  Per out;
  put(out, value);
  return out.done();
}
inline constexpr Cause kUnspecifiedCause{0, 0}, kUnknownLocalId{0, 14}, kInconsistentId{0, 15},
    kNgranReason{0, 3}, kUserInactivity{0, 20}, kNoRadioResources{0, 22}, kRadioFailure{0, 24},
    kUnknownSession{0, 26}, kUnknownFlow{0, 27}, kSessionTwice{0, 28}, kFlowTwice{0, 29},
    kNotSupported5qi{0, 34}, kNasNormalRelease{2, 0}, kTransferSyntax{3, 0}, kSyntaxReject{3, 1},
    kSyntaxNotify{3, 2}, kIncompatibleState{3, 3}, kSemantic{3, 4}, kUnknownPlmn{4, 4},
    kOverloadedAmf{4, 0};

// One ENUMERATED with an extension marker and `count` bits
inline Octets enumerated(unsigned value, unsigned count) {
  return Per().bits(0, 1).bits(value, count).done();
}

// CriticalityDiagnostics: procedureCode, triggeringMessage, procedureCriticality, one item for
// every IE {criticality, id, error}
struct Diagnostics {
  std::optional<unsigned> procedure, type, criticality;
  std::vector<std::vector<unsigned>> ies;
};
inline Octets diagnostics(const Diagnostics& in) {
  Per out;
  out.bits(0, 1).bits(in.procedure.has_value(), 1).bits(in.type.has_value(), 1);
  out.bits(in.criticality.has_value(), 1).bits(!in.ies.empty(), 1).bits(0, 1);
  if (in.procedure) out.number(*in.procedure, 1);
  if (in.type) out.bits(*in.type, 2);
  if (in.criticality) out.bits(*in.criticality, 2);
  if (!in.ies.empty()) {
    out.number(in.ies.size() - 1, 1);
    for (const auto& ie : in.ies) {  // criticality, id, error
      out.bits(0, 2).bits(ie.at(0), 2).number(ie.at(1), 2).bits(0, 1).bits(ie.at(2), 1);
    }
  }
  return out.done();
}

// PLMN 001-01, 001-02 and 001-03 in 9.3.3.5
inline const Octets kPlmn = {0x00, 0xF1, 0x10}, kOtherPlmn = {0x00, 0xF1, 0x20},
                    kThirdPlmn = {0x00, 0xF1, 0x30};

// GUAMI: PLMN, region, set, pointer
inline void put_guami(Per& out, const Octets& plmn, unsigned region, unsigned set,
                      unsigned pointer) {
  out.bits(0, 2).octets(plmn).bits(region, 8).bits(set, 10).bits(pointer, 6);
}

struct Slice {
  unsigned sst;
  std::optional<unsigned> sd;
};
inline void put(Per& out, const Slice& slice) {
  out.bits(0, 1).bits(slice.sd.has_value(), 1).bits(0, 1).bits(slice.sst, 8);
  if (slice.sd) out.number(*slice.sd, 3);
}

// TAI
inline void put_tai(Per& out, const Octets& plmn, unsigned tac) {
  out.bits(0, 2).octets(plmn).number(tac, 3);
}

// The two rates of an AggregateMaximumBitRate: BitRate has up to 6 octets.
inline Octets ambr(uint64_t dl, uint64_t ul) {
  Per out;
  out.bits(0, 2).bits(0, 1);
  put_integer(out, dl, 3);
  out.bits(0, 1);
  put_integer(out, ul, 3);
  return out.done();
}

// UE-associated Logical NG-connection Item
struct Connection {
  std::optional<uint64_t> amf;
  std::optional<uint32_t> ran;
};
inline void put(Per& out, const Connection& connection) {
  out.bits(0, 1).bits(connection.amf.has_value(), 1).bits(connection.ran.has_value(), 1).bits(0, 1);
  if (connection.amf) put_amf_id(out, *connection.amf);
  if (connection.ran) put_ran_id(out, *connection.ran);
}
inline Octets connections(const std::vector<Connection>& in) {
  Per out;
  out.length(in.size());  // the upper bound of 64K is no bound for the length (X.691 11.9.4)
  for (const Connection& connection : in) put(out, connection);
  return out.done();
}
// ResetType
inline Octets reset_all() { return {0x00}; }
inline Octets reset_part(const std::vector<Connection>& in) {
  const Octets list = connections(in);
  return Per().bits(1, 2).octets(list).done();
}

// QosFlowIdentifier
inline void put_qfi(Per& out, unsigned qfi) { out.bits(0, 1).bits(qfi, 6); }
// QosFlowListWithCause
struct FailedFlow {
  unsigned qfi;
  Cause cause;
};
inline void put(Per& out, const std::vector<FailedFlow>& flows) {
  out.bits(flows.size() - 1, 6);
  for (const FailedFlow& flow : flows) {
    out.bits(0, 2);
    put_qfi(out, flow.qfi);
    put(out, flow.cause);
  }
}
// QosFlowLevelQosParameters of 5QI 9 with ARP 8
inline void put_qos(Per& out) {
  out.bits(0, 5).bits(0, 2).bits(0, 5).number(9, 1).bits(0, 2).bits(7, 4).bits(0, 4);
}

// GTPTunnel in UPTransportLayerInformation
struct Tunnel {
  Octets address;
  uint32_t teid;
};
inline void put(Per& out, const Tunnel& tunnel) {
  out.bits(0, 1).bits(0, 2).bits(0, 1).bits(8 * tunnel.address.size() - 1, 8);
  out.octets(tunnel.address).number(tunnel.teid, 4);
}

// The container in a transfer
inline Octets container(const std::vector<Ie>& ies) {
  Per out;
  out.octets({0x00}).number(ies.size(), 2);
  for (const Ie& ie : ies) out.number(ie.id, 2).octets({ie.criticality}).string(ie.value);
  return out.done();
}

}  // namespace gstack::ran::ngap::test
