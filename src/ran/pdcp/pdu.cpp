#include "ran/pdcp/pdu.h"

namespace gstack::ran::pdcp {

std::optional<StatusReport> read_status_report(std::span<const uint8_t> pdu) noexcept {
  if (pdu.size() < kStatusReportHeader) {
    return std::nullopt;
  }
  return StatusReport{
      .fmc = uint32_t{pdu[1]} << 24 | uint32_t{pdu[2]} << 16 | uint32_t{pdu[3]} << 8 | pdu[4],
      .bitmap = pdu.subspan(kStatusReportHeader)};
}

void write_status_report_header(std::span<uint8_t> pdu, uint32_t fmc) noexcept {
  pdu[0] = kStatusReport;
  pdu[1] = static_cast<uint8_t>(fmc >> 24);
  pdu[2] = static_cast<uint8_t>(fmc >> 16);
  pdu[3] = static_cast<uint8_t>(fmc >> 8);
  pdu[4] = static_cast<uint8_t>(fmc);
}

}  // namespace gstack::ran::pdcp
