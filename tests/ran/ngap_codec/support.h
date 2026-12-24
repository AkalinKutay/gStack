#pragma once

#include <gtest/gtest.h>

#include <array>
#include <charconv>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "ran/ngap/codec/codec.h"

namespace gstack::ran::ngap::test {

inline Bytes parse_hex(const std::string& hex) {
  Bytes octets(hex.size() / 2);
  for (size_t i = 0; i < octets.size(); ++i) {
    const char* digits = hex.data() + 2 * i;
    const auto [end, error] = std::from_chars(digits, digits + 2, octets[i], 16);
    if (error != std::errc{} || end != digits + 2) throw std::runtime_error("not hex: " + hex);
  }
  return octets;
}

// The fields of every line of tests/vectors/ngap/<file>, made by gen_vectors.py there.
inline std::vector<std::vector<std::string>> read_lines(const std::string& file) {
  std::ifstream in(std::string(GSTACK_VECTORS_DIR) + "/ngap/" + file);
  std::vector<std::vector<std::string>> lines;
  for (std::string line; std::getline(in, line);) {
    std::istringstream words(line);
    auto& fields = lines.emplace_back();
    for (std::string word; words >> word;) fields.push_back(word);
  }
  if (lines.empty()) throw std::runtime_error(file + ": missing or empty");
  return lines;
}

// A message of downlink.txt or uplink.txt.
inline Bytes vector_octets(const std::string& file, const std::string& name) {
  for (const auto& fields : read_lines(file)) {
    if (fields.at(0) == name) return parse_hex(fields.at(1));
  }
  throw std::runtime_error("no vector " + name);
}

// --- Values as text, for comparisons ----------------------------------------------------------

[[gnu::format(printf, 1, 2)]] inline std::string print(const char* format, ...) {
  std::array<char, 256> out{};
  va_list arguments;
  va_start(arguments, format);
  std::vsnprintf(out.data(), out.size(), format, arguments);
  va_end(arguments);
  return out.data();
}
inline std::string str(const Plmn& plmn) {
  return print("%03u-%0*u", unsigned{plmn.mcc}, int{plmn.mnc_digits}, unsigned{plmn.mnc});
}
inline std::string str(const Snssai& slice) {
  return slice.has_sd ? print("%u-%06x", unsigned{slice.sst}, slice.sd)
                      : print("%u", unsigned{slice.sst});
}
inline std::string str(const Guami& guami) {
  return str(guami.plmn) + print("/%02x/%03x/%02x", unsigned{guami.region}, unsigned{guami.set},
                                 unsigned{guami.pointer});
}
inline std::string str(const Tai& tai) { return str(tai.plmn) + print("/%06x", tai.tac); }
inline std::string str(const FiveGSTmsi& tmsi) {
  return print("%03x/%02x/%08x", unsigned{tmsi.amf_set}, unsigned{tmsi.amf_pointer}, tmsi.tmsi);
}
inline std::string str(const NgapCause& cause) {  // group (in the order of CHOICE Cause), value
  return print("%u/%u", static_cast<unsigned>(cause.group), unsigned{cause.value});
}
inline std::string str(const IeDiagnostic& ie) {
  return print("%u:%u:%u", unsigned{ie.id}, static_cast<unsigned>(ie.criticality),
               static_cast<unsigned>(ie.error));
}
inline std::string str(const Ambr& ambr) {
  return print("%llu/%llu", static_cast<unsigned long long>(ambr.dl),
               static_cast<unsigned long long>(ambr.ul));
}
inline std::string str(const LogicalConnection& connection) {
  return (connection.amf ? std::to_string(*connection.amf) : "-") + "/" +
         (connection.ran ? std::to_string(*connection.ran) : "-");
}
inline std::string str(const GtpTunnel& tunnel) {
  std::string out;
  for (size_t i = 0; i < tunnel.peer.len; ++i) out += print("%02x", unsigned{tunnel.peer.bytes[i]});
  return out + print("#%08x", tunnel.teid);
}
inline std::string str(const SecurityPolicy& policy) {  // integrity, confidentiality, UL, DL
  return print("%u/%u/%u/%u", static_cast<unsigned>(policy.integrity),
               static_cast<unsigned>(policy.confidentiality), policy.max_integrity_kbps_ul,
               policy.max_integrity_kbps_dl);
}
// QFI: 5QI, priority, AN PDB, PER, averaging window; GFBR DL/UL, MFBR DL/UL, 'n': notification
// control; ARP with 'c': can preempt, 'v': preemptable
inline std::string str(const QosFlowSetup& flow) {
  const FlowQos& qos = flow.qos;
  std::string out = print("%u: %u p%u %ums %ue-%u", unsigned{flow.qfi}, unsigned{qos.five_qi},
                          unsigned{qos.priority_level}, unsigned{qos.an_pdb_ms},
                          unsigned{qos.per_scalar}, unsigned{qos.per_exponent});
  if (qos.gbr) {
    out += print(" w%u", unsigned{qos.averaging_ms}) + " " + str(Ambr{qos.gfbr_dl, qos.gfbr_ul}) +
           " " + str(Ambr{qos.mfbr_dl, qos.mfbr_ul}) + (qos.notification_control ? "n" : "");
  } else {
    EXPECT_EQ(qos.averaging_ms, 0);
    EXPECT_FALSE(qos.notification_control);
    EXPECT_EQ(qos.gfbr_dl + qos.gfbr_ul + qos.mfbr_dl + qos.mfbr_ul, 0U);
  }
  return out + print(" arp%u", unsigned{flow.arp.priority}) + (flow.arp.can_preempt ? "c" : "") +
         (flow.arp.preemptable ? "v" : "");
}
inline std::string str(const QosFlowCause& flow) {
  return print("%u: ", unsigned{flow.qfi}) + str(flow.cause);
}
inline std::string str(const SessionRelease& session) {
  return print("%u: ", unsigned{session.id}) + str(session.cause);
}
template <class T>
std::string str(const std::optional<T>& value) {
  return value ? str(*value) : "none";
}
template <class T>
std::vector<std::string> strs(const std::vector<T>& values) {
  std::vector<std::string> out;
  out.reserve(values.size());
  for (const T& value : values) out.push_back(str(value));
  return out;
}
using Strings = std::vector<std::string>;

}  // namespace gstack::ran::ngap::test
