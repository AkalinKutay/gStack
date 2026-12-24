#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "common/rt/rt_path.h"
#include "ran/api/types.h"
#include "ran/mac/pdu/lcid.h"

// MAC PDUs on the DL-SCH, TS 38.321 V17.15.0 6.1.2, 6.1.3 and 6.1.5. They are written into the
// block that L1 sends; every octet of it is written.
namespace gstack::ran {

// With subheader; for the size of a TB.
inline constexpr size_t kTimingAdvanceCeBytes = 2;
inline constexpr size_t kContentionResolutionCeBytes = 7;
constexpr size_t sdu_with_subheader(size_t sdu_bytes) noexcept {
  return sdu_bytes + (sdu_bytes < 256 ? 2 : 3);
}

// One PDU: CEs first, then SDUs, then finish().
//
//   DlPduWriter writer(tb);
//   writer.add_timing_advance(0, 31);
//   while (const size_t bytes = rlc->pull_pdu(writer.sdu_space(), slot)) {
//     writer.commit_sdu(lcid, bytes);
//   }
//   writer.finish();
class DlPduWriter {
 public:
  GSTACK_RT explicit DlPduWriter(std::span<uint8_t> tb) noexcept : tb_(tb) {}

  // 6.1.3.4. tag: 0 with one timing advance group; t_a: 0-63. false: no room, nothing is written.
  [[nodiscard]] GSTACK_RT bool add_timing_advance(uint8_t tag, uint8_t t_a) noexcept;
  // 6.1.3.3: the first 6 octets of the CCCH SDU of Msg3.
  [[nodiscard]] GSTACK_RT bool add_contention_resolution(
      std::span<const uint8_t, 6> ccch_sdu) noexcept;

  // Where the next SDU has to be written: the most the PDU can still hold. Empty: no room for one.
  GSTACK_RT std::span<uint8_t> sdu_space() const noexcept;
  // The first sdu_bytes octets of sdu_space() are an SDU of the LCID, 0 for CCCH. 0 bytes: nothing.
  GSTACK_RT void commit_sdu(Lcid lcid, size_t sdu_bytes) noexcept;
  // Both in one for an SDU that is ready. false: no room, nothing is written.
  [[nodiscard]] GSTACK_RT bool add_sdu(Lcid lcid, std::span<const uint8_t> sdu) noexcept;

  // Fills the rest with padding.
  GSTACK_RT void finish() noexcept;
  // Without padding.
  GSTACK_RT size_t bytes_used() const noexcept { return used_; }

 private:
  std::span<uint8_t> tb_;
  size_t used_ = 0;
  bool has_sdu_ = false;
};

struct RarUlGrant {  // TS 38.213 V17.14.0 Table 8.2-1
  bool freq_hopping;
  uint16_t freq_alloc;  // 14 bits; the UE reads the least significant ones that its BWP needs (8.3)
  uint8_t time_alloc;   // 4 bits
  uint8_t mcs;          // 4 bits
  uint8_t tpc;          // 3 bits, Table 8.2-2: -6 dB + 2 dB * tpc
  bool csi_request;     // reserved
};
struct RandomAccessResponse {  // 6.2.3
  uint8_t preamble;            // RAPID, 0-63
  uint16_t t_a;                // 12 bits; 0-3846 (TS 38.213 4.2)
  RarUlGrant grant;
  Rnti tc_rnti;
};

inline constexpr size_t kBackoffBytes = 1;
inline constexpr size_t kRarBytes = 8;  // with subheader

// The whole PDU with padding. backoff_index: 0-15 (7.2). There must be a backoff index or a
// response. false: it does not fit, nothing is written.
[[nodiscard]] GSTACK_RT bool write_rar_pdu(
    std::span<uint8_t> tb, std::optional<uint8_t> backoff_index,
    std::span<const RandomAccessResponse> responses) noexcept;

}  // namespace gstack::ran
