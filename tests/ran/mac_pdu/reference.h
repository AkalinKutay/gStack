#pragma once

// A second, plain reading of TS 38.321 V17.15.0 6.1.2 and 6.2.1 for the unit tests and the fuzz
// target: it copies every payload and shares no code with src/ran/mac/pdu.

#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace gstack::ran::reference {

using Octets = std::vector<uint8_t>;

// "0 0 111010 / 01000110": the bits of a figure, first one most significant. Everything else but 0
// and 1 is for the reader.
inline Octets bits(std::string_view text) {
  Octets out;
  size_t n = 0;
  for (const char c : text) {
    if (c != '0' && c != '1') {
      continue;
    }
    if (n % 8 == 0) {
      out.push_back(0);
    }
    out.back() = static_cast<uint8_t>(out.back() | (c - '0') << (7 - n % 8));
    ++n;
  }
  if (n % 8 != 0) {
    throw std::invalid_argument("not a whole number of octets");
  }
  return out;
}

struct SubPdu {
  int lcid;
  size_t offset;
  Octets payload;
  bool long_format;  // F = 1
  friend bool operator==(const SubPdu&, const SubPdu&) = default;
};

struct Pdu {
  std::vector<SubPdu> subs;
  // "padding", "end of PDU", "reserved", "unsupported", "length" or "too many"
  std::string end;
  size_t end_offset;  // of the subheader that ended it
};

struct Direction {
  std::map<int, size_t> fixed;  // LCID to size
  std::set<int> variable, reserved;
  bool limited = false;  // ran-protocols.md 2.7: 32 subPDUs and one more for every 32 octets
};

inline Direction uplink() {  // Table 6.2.1-2
  Direction d;
  d.fixed = {{0, 8}, {35, 6}, {36, 8}, {52, 6}, {57, 2}, {58, 2}, {59, 1}, {61, 1}};
  d.variable = {60, 62};
  d.reserved = {37, 38, 39, 40, 41, 42, 47};
  d.limited = true;
  for (int lcid = 1; lcid <= 32; ++lcid) {
    d.variable.insert(lcid);
  }
  return d;
}

inline Direction downlink() {  // Table 6.2.1-1, what the gNB sends
  Direction d;
  d.fixed = {{61, 1}, {62, 6}};
  for (int lcid = 0; lcid <= 32; ++lcid) {
    d.variable.insert(lcid);
  }
  for (int lcid = 35; lcid <= 46; ++lcid) {
    d.reserved.insert(lcid);
  }
  return d;
}

inline Pdu split(std::span<const uint8_t> octets, const Direction& direction) {
  const Octets pdu(octets.begin(), octets.end());
  Pdu out{{}, "end of PDU", pdu.size()};
  size_t at = 0;
  while (at < pdu.size()) {
    const size_t start = at;
    const auto stop = [&](const char* why) {
      out.end = why;
      out.end_offset = start;
      return out;
    };
    const int first = pdu.at(at++);
    const int lcid = first % 64;
    if (lcid == 63) {
      return stop("padding");
    }
    if (direction.reserved.contains(lcid)) {
      return stop("reserved");
    }
    size_t length = 0;
    const bool long_format = first / 64 % 2 == 1;
    if (const auto fixed = direction.fixed.find(lcid); fixed != direction.fixed.end()) {
      length = fixed->second;
    } else if (direction.variable.contains(lcid)) {
      for (int i = 0; i < (long_format ? 2 : 1); ++i) {
        if (at == pdu.size()) {
          return stop("length");
        }
        length = 256 * length + pdu.at(at++);
      }
    } else {
      return stop("unsupported");
    }
    if (at + length > pdu.size()) {
      return stop("length");
    }
    if (direction.limited && out.subs.size() == 32 + pdu.size() / 32) {
      return stop("too many");
    }
    const auto payload = pdu.begin() + static_cast<ptrdiff_t>(at);
    out.subs.push_back(
        {lcid, at, Octets(payload, payload + static_cast<ptrdiff_t>(length)), long_format});
    at += length;
  }
  return out;
}

}  // namespace gstack::ran::reference
