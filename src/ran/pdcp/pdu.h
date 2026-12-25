#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "common/rt/rt_path.h"

// Formats and numbers of TS 38.323 V17.5.0.
namespace gstack::ran::pdcp {

inline constexpr size_t kMaxSduBytes = 9000;         // 4.3.1
inline constexpr size_t kMaxControlPduBytes = 9000;  // 4.3.1
inline constexpr size_t kMacBytes = 4;               // 6.3.4

// The first octet
inline constexpr uint8_t kDataPdu = 0x80;       // D/C, table 6.3.7-1; reserved in the PDU of an SRB
inline constexpr uint8_t kStatusReport = 0x00;  // PDU type, table 6.3.8-1
inline constexpr uint8_t kRohcFeedback = 0x10;
inline constexpr uint8_t kControlTypeMask = 0x70;

// The PDCP SN of a bearer and what follows from its length.
class SnFormat {
 public:
  constexpr explicit SnFormat(uint8_t bits) noexcept : bits_(bits) {}

  constexpr uint32_t of(uint32_t count) const noexcept { return count & (size() - 1); }
  constexpr uint32_t size() const noexcept { return uint32_t{1} << bits_; }
  constexpr uint32_t window() const noexcept { return size() / 2; }  // Window_Size, 7.2
  constexpr size_t header_bytes() const noexcept { return bits_ == 12 ? 2 : 3; }

  // Figures 6.2.2.1-1 (first = 0), 6.2.2.2-1 and 6.2.2.3-1 (first = kDataPdu)
  GSTACK_RT constexpr void write_header(std::span<uint8_t> pdu, uint8_t first,
                                        uint32_t count) const noexcept {
    const uint32_t sn = of(count);
    size_t at = 0;
    if (bits_ != 12) {
      pdu[at++] = static_cast<uint8_t>(sn >> 16);
    }
    pdu[at++] = static_cast<uint8_t>(sn >> 8);
    pdu[at] = static_cast<uint8_t>(sn);
    pdu[0] = static_cast<uint8_t>(pdu[0] | first);
  }
  // Reserved bits are ignored (6.3.6). The PDU has header_bytes() or more.
  GSTACK_RT constexpr uint32_t read_sn(std::span<const uint8_t> pdu) const noexcept {
    return bits_ == 12 ? of(uint32_t{pdu[0]} << 8 | pdu[1])
                       : of(uint32_t{pdu[0]} << 16 | uint32_t{pdu[1]} << 8 | pdu[2]);
  }

  // RCVD_COUNT of 5.2.2.1. nullopt: before COUNT 0, or 2^32 - 1, after which RX_NEXT would wrap.
  GSTACK_RT constexpr std::optional<uint32_t> received_count(uint32_t rx_deliv,
                                                             uint32_t rcvd_sn) const noexcept {
    const int64_t sn_deliv = of(rx_deliv);
    int64_t count = int64_t{rx_deliv} - sn_deliv + rcvd_sn;
    if (rcvd_sn < sn_deliv - window()) {
      count += size();
    } else if (rcvd_sn >= sn_deliv + window()) {
      count -= size();
    }
    if (count < 0 || count >= UINT32_MAX) {
      return std::nullopt;
    }
    return static_cast<uint32_t>(count);
  }

 private:
  uint8_t bits_;  // 12 | 18
};

inline constexpr size_t kStatusReportHeader = 5;  // the first octet and FMC, figure 6.2.3.1-1

struct StatusReport {
  uint32_t fmc;
  std::span<const uint8_t> bitmap;

  // The COUNTs from here on are not in the report.
  GSTACK_RT constexpr uint64_t end() const noexcept {
    return uint64_t{fmc} + 1 + uint64_t{bitmap.size()} * 8;
  }
  // count < end()
  GSTACK_RT constexpr bool received(uint32_t count) const noexcept {
    if (count <= fmc) {
      return count < fmc;
    }
    const uint32_t bit = count - fmc - 1;  // table 6.3.10-1: the first bit is FMC + 1
    return (bitmap[bit / 8] >> (7 - bit % 8) & 1) != 0;
  }
};
// nullopt: shorter than the FMC
GSTACK_RT std::optional<StatusReport> read_status_report(std::span<const uint8_t> pdu) noexcept;
// The header; the bitmap is up to the caller.
GSTACK_RT void write_status_report_header(std::span<uint8_t> pdu, uint32_t fmc) noexcept;

}  // namespace gstack::ran::pdcp
