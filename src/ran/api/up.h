#pragma once

#include <cstdint>
#include <type_traits>

#include "ran/api/types.h"

// Commands from ran-cp to ran-up and events back (ran-protocols.md 10.3).
namespace gstack::ran {

struct PdcpConfig {
  uint8_t sn_bits;  // 12 | 18, the same in both directions
  bool rlc_am, status_report_required;
  uint16_t discard_ms, t_reordering_ms;  // kInf16: infinity
  uint8_t rohc_max_cid;                  // 0: notUsed (4.6)
  bool rohc_rtp, rohc_udp;
  // The first byte of the SDUs is an SDAP header: neither ciphered nor compressed, but covered by
  // the integrity protection (TS 38.323 V17.5.0 5.7.4, 5.8, 5.9). As in SdapConfig, and fixed like
  // it.
  bool sdap_ul_header, sdap_dl_header;
};
struct SdapConfig {  // of one DRB (5)
  bool default_drb;
  bool ul_header, dl_header;  // do not change after AddDrb
  uint64_t qfi_mask;          // bit = QFI; a single one without ul_header
};
struct UlPerTarget {  // 2.4.1; ran-up reports UlPerNotFulfilled against it
  uint8_t scalar, exponent;
  uint16_t averaging_ms;  // 0: no notification control
};

struct UpCommand {
  enum class Type : uint8_t {
    AddSession,
    ModifySession,
    RemoveSession,
    AddDrb,
    ModifyDrb,
    RemoveDrb,
    ReestablishDrb,
    SetUeLimits,
    RemoveUe
  } type;
  struct Tunnel {
    GtpTunnel ul;
    uint32_t dl_teid;  // given out by ran-cp (7.3)
  };
  // A key comes only with the command that sets up or re-establishes the DRB, so it cannot get
  // separated from the epoch.
  struct DrbConfig {
    uint16_t epoch;  // not read in ModifyDrb
    PdcpConfig pdcp;
    SdapConfig sdap;
    SecurityConfig sec;  // not read in ModifyDrb
    UlPerTarget ul_per;
  };
  struct Reestablish {  // 9.5
    uint16_t epoch;
    SecurityConfig sec;
  };

  uint32_t seq;  // see L2Command.seq
  UeKey ue;
  PduSessionId session;
  DrbId drb;
  union {
    Tunnel tunnel;         // AddSession, ModifySession
    DrbConfig drb_config;  // AddDrb, ModifyDrb
    Reestablish reestablish;
    uint16_t epoch;                  // RemoveDrb
    uint32_t integrity_max_kbps_dl;  // SetUeLimits; 0: no limit (6.7)
  };
};

struct UpEvent {
  enum class Type : uint8_t {
    Applied,  // for ReestablishDrb only (9.5)
    IntegrityFailure,
    CountThreshold,
    UlPerNotFulfilled,
    UlPerFulfilled,
    Activity,
    GtpErrorIndication,
    N3PathFailure
  } type;
  struct Activity {
    uint32_t idle_ms;      // since the last data of the UE (6.4)
    uint32_t active_drbs;  // with data since the report before; bit = DrbId (2.11)
  };
  uint32_t seq;
  UeKey ue;  // N3PathFailure: kNoUe
  PduSessionId session;
  DrbId drb;
  union {
    uint16_t epoch;     // Applied: the largest that both directions have reached
    uint32_t count;     // IntegrityFailure, CountThreshold: COUNT of PDCP
    Activity activity;  // once a second
    IpAddress peer;     // N3PathFailure
  };
};

static_assert(std::is_trivially_copyable_v<UpCommand> && std::is_trivially_copyable_v<UpEvent>);

}  // namespace gstack::ran
