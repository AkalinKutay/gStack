#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <type_traits>

#include "common/buffer/buffer_ptr.h"
#include "common/types.h"

// Types shared by all of src/ran (ran-protocols.md 10.1). Numbers are in physical units: ms, bytes,
// slots, dB. Only rrc/codec and ngap/codec translate to and from ASN.1.
namespace gstack::ran {

enum class UeIndex : uint16_t {};  // 0 ... max_ue - 1
using Rnti = uint16_t;
using Lcid = uint8_t;
using DrbId = uint8_t;
using Qfi = uint8_t;
using PduSessionId = uint8_t;

inline constexpr size_t kMaxUe = 32, kMaxDrb = 16, kMaxLc = 2 + kMaxDrb, kMaxHarq = 16, kMaxLcg = 8;
inline constexpr uint16_t kInf16 = 0xFFFF;  // "infinity" in fields that hold ms or a count
inline constexpr uint32_t kInf32 = 0xFFFFFFFF;

// LCID of a DRB, 1-29 (6.8.6). LCID 1 and 2 are the SRBs.
constexpr Lcid drb_lcid(DrbId drb) noexcept { return static_cast<Lcid>(drb + 3); }

// C-RNTIs (2.6). ran-slot gives out TC-RNTIs from the first range and keeps a FIFO of them. The new
// C-RNTI of a key refresh is in the RRC message before ran-slot hears of it (9.5), so ran-cp takes
// it from the second range, which never enters that FIFO, and keeps a FIFO of its own. It puts a
// value back when ran-slot has given it up, which it knows from
//   the barrier in ul_srb, if the UE has changed over to another C-RNTI or the refresh is void;
//   the ConfigReleased of the active configuration, if the UE was removed.
// ran-slot has queued the HarqRelease for the old C-RNTI before it writes either of them.
inline constexpr Rnti kFirstTcRnti = 0x4601, kLastTcRnti = 0xEFFF;
inline constexpr Rnti kFirstRefreshRnti = 0xF000, kLastRefreshRnti = 0xFFEF;

// Every message between threads names its UE. The receiver drops a message whose generation is not
// the current one and gives up the BufferRef in it, so nothing late reaches the next UE.
struct UeKey {
  UeIndex index;
  uint16_t generation;
  friend constexpr bool operator==(const UeKey&, const UeKey&) = default;
};
inline constexpr UeKey kNoUe{UeIndex{0xFFFF}, 0};  // no UE context yet
struct BearerId {
  UeKey ue;
  Lcid lcid;
  uint16_t epoch;  // 9.5
};
struct IpAddress {
  std::array<uint8_t, 16> bytes;
  uint8_t len;  // 4 | 16
};
struct GtpTunnel {  // the far end
  IpAddress peer;
  uint32_t teid;
};
struct Plmn {
  uint16_t mcc, mnc;
  uint8_t mnc_digits;  // 2 | 3
};
struct Snssai {
  uint8_t sst;
  bool has_sd;
  uint32_t sd;
};

// --- Messages of the bearers (10.2) -----------------------------------------------------------

struct RlcSdu {  // dl_sdu, dl_srb
  BearerId bearer;
  BufferRef sdu;
  uint32_t pdcp_sn;
  uint32_t arrival_us;  // SlotClock::now_ns() / 1000, low 32 bits
};
struct RlcRxSdu {  // ul_sdu, ul_srb
  BearerId bearer;
  BufferRef sdu;  // without block in a barrier
  bool barrier;   // here the bearer changes to the epoch in bearer
};
struct RlcStatus {  // rlc_status
  enum class Type : uint8_t { Delivered, TxFill, Barrier } type;
  BearerId bearer;
  // Delivered: PDCP SN of the last SDU of an unbroken run that was delivered (UM: sent or
  // discarded);
  // TxFill: bytes in RLC; Barrier: 0
  uint32_t value;
};

// --- Security (4.4) ---------------------------------------------------------------------------

enum class NeaId : uint8_t { Nea0, Nea1, Nea2, Nea3 };
enum class NiaId : uint8_t { Nia0, Nia1, Nia2, Nia3 };
struct SecurityConfig {
  NeaId nea;
  NiaId nia;
  bool cipher, integrity;                // false: not applied in this direction
  std::array<uint8_t, 16> k_enc, k_int;  // SRB: K_RRCenc, K_RRCint; DRB: K_UPenc, K_UPint
};

static_assert(std::is_trivially_copyable_v<RlcSdu> && std::is_trivially_copyable_v<RlcRxSdu> &&
              std::is_trivially_copyable_v<RlcStatus>);

}  // namespace gstack::ran
