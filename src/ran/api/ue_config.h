#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <type_traits>

#include "common/rt/rt_path.h"
#include "common/types.h"
#include "ran/api/config.h"
#include "ran/api/types.h"

// Configuration of one UE (ran-protocols.md 10.3). MAC and RLC apply it, and rrc/codec builds the
// CellGroupConfig from the same object, so both ends cannot disagree.
namespace gstack::ran {

// The fields have no default values: whoever makes one of these fills in all of it.
// NOLINTBEGIN(cppcoreguidelines-pro-type-member-init)
struct RlcConfig {
  enum class Mode : uint8_t { Am, Um } mode;
  uint8_t sn_bits;                          // AM: 12 | 18, UM: 6 | 12
  uint16_t t_poll_retransmit_ms, poll_pdu;  // AM only
  uint32_t poll_byte;                       // AM only
  uint8_t max_retx_threshold;               // AM only
  uint16_t t_reassembly_ms;
  uint16_t t_status_prohibit_ms;  // AM only
  uint16_t discard_ms;            // UM only: discardTimer of PDCP (3.4)
};
struct FlowQos {  // 2.4.1; the strictest values if a DRB carries several flows
  uint8_t five_qi, priority_level;
  bool gbr, notification_control;
  uint16_t an_pdb_ms, averaging_ms;
  uint8_t per_scalar, per_exponent;             // PER = scalar * 10^-exponent
  uint64_t gfbr_dl, gfbr_ul, mfbr_dl, mfbr_ul;  // bit/s; 0 if not GBR
};
struct LogicalChannelConfig {
  Lcid lcid;
  DrbId drb;       // 0: SRB
  uint16_t epoch;  // read only for an LCID that is new (9.5)
  RlcConfig rlc;
  uint8_t priority, lcg;  // LCP parameters of the UE (2.7), with the next two
  uint32_t pbr_kbyte_s;
  uint16_t bsd_ms;
  bool integrity;  // of the user plane; counts for the UL rate limit (6.7)
  FlowQos qos;     // not read for an SRB
};
struct DrxConfig {  // 2.11
  bool enabled;
  uint16_t long_cycle_ms, start_offset_ms, on_duration_ms, inactivity_ms;
  uint8_t rtt_dl_symbols, rtt_ul_symbols;
  uint16_t retx_dl_slots, retx_ul_slots;
};
struct UeSchedConfig {
  uint64_t ambr_dl, ambr_ul;              // bit/s; the limit the RAN enforces (2.4.1)
  uint32_t integrity_max_kbps_ul;         // 0: no limit (6.7)
  uint16_t time_alignment_ms;             // 2.10
  uint16_t bsr_periodic_ms, bsr_retx_ms;  // 2.8
  uint16_t phr_periodic_ms, phr_prohibit_ms;
  uint8_t phr_change_db;
  DrxConfig drx;
};
struct HarqConfig {
  uint8_t dl_processes, ul_processes, max_tx;  // 16, 16, 4 (2.3)
};
struct PdcchConfig {  // CORESET 1 and the UE's search space 2 (2.4)
  uint8_t coreset_id, search_space_id;
  uint64_t coreset_rb_bitmap;  // groups of 6 RBs, as in phy::PdcchPdu.freq_domain_bitmap
  uint8_t coreset_symbols;
  std::array<uint8_t, 5> candidates;  // AL 1, 2, 4, 8, 16
  uint16_t dmrs_scrambling_id;
};
enum class McsTable : uint8_t { Qam64, Qam256 };  // TS 38.214 V17.16.0 Tables 5.1.3.1-1, -2
struct PdschConfig {
  McsTable mcs_table;
  uint8_t max_mimo_layers;  // 1
  uint8_t dmrs_type, dmrs_additional_pos;
  uint16_t dmrs_scrambling_id, data_scrambling_id;
  StaticVector<TimeAlloc, 2> alloc;
};
struct PuschConfig {
  McsTable mcs_table;
  uint8_t dmrs_type, dmrs_additional_pos;
  uint16_t dmrs_scrambling_id, data_scrambling_id;
  StaticVector<TimeAlloc, 8> alloc;
  // Indices of TS 38.213 V17.14.0 9.3
  std::array<uint8_t, 3> beta_offset_harq;  // up to 2, 3-11, more than 11 bits
  std::array<uint8_t, 2> beta_offset_csi1;  // up to 11, more than 11 bits
  uint8_t alpha_scaling;                    // coded as phy::PuschUci.alpha_scaling
  int8_t p0_ue_db;
  uint8_t alpha_x10;
  bool delta_mcs;
};
struct PucchResource {               // intraSlotFrequencyHopping is always on
  uint8_t id, format;                // format 0 | 2
  uint16_t start_rb, second_hop_rb;  // PRBs of the UL BWP
  uint8_t start_symbol, n_symbols;
  uint8_t n_rb;                  // format 2: nrofPRBs
  uint8_t initial_cyclic_shift;  // format 0
};
struct PucchConfig {    // 2.13
  uint8_t pucch_index;  // u, 0-35
  StaticVector<PucchResource, 6> resources;
  StaticVector<uint8_t, 8> set0, set1;  // resource ids; the place is the PRI
  uint8_t f2_max_code_rate_x100;
  bool simultaneous_harq_csi;
  StaticVector<uint8_t, 8> dl_data_to_ul_ack;  // K1; the place is the value of the DCI field
  int8_t p0_ue_db, delta_f0_db, delta_f2_db;
};
struct SrConfig {
  bool enabled;
  uint8_t pucch_resource;
  uint16_t period_slots, offset_slots;
  uint8_t prohibit_ms, trans_max;
};
struct CsiReportConfig {
  bool enabled;
  uint8_t pucch_resource;
  uint16_t period_slots, offset_slots;
  McsTable cqi_table;
};
struct SrsConfig {
  bool enabled;
  uint8_t symbol, comb, comb_offset, cyclic_shift, c_srs, b_srs;
  uint16_t period_slots, offset_slots, sequence_id;
  int16_t p0_dbm;     // even, -202 ... 24
  uint8_t alpha_x10;  // 0, 4 ... 10
};
struct UeL2Config {
  UeSchedConfig sched;
  HarqConfig harq;
  StaticVector<LogicalChannelConfig, kMaxLc> channels;  // 2 SRBs and 16 DRBs
  PdcchConfig pdcch;
  PdschConfig pdsch;
  PuschConfig pusch;
  PucchConfig pucch;
  SrConfig sr;
  CsiReportConfig csi;
  SrsConfig srs;
};
// NOLINTEND(cppcoreguidelines-pro-type-member-init)
static_assert(std::is_trivially_copyable_v<UeL2Config>);

inline constexpr size_t kUeConfigs = 4 * kMaxUe;
inline constexpr uint16_t kNoUeConfig = 0xFFFF;

// Rings carry an index into this pool instead of a UeL2Config. ran-cp owns it; ran-slot only calls
// view(). An entry belongs to ran-cp until its index is written to l2_cmd and again when
// L2Event::ConfigReleased has brought it back; in between nobody changes it. ran-cp lets a UE have
// four indices outstanding at most, so acquire() always finds one.
class UeConfigPool {
 public:
  UeConfigPool() noexcept {
    while (!free_.full()) {
      free_.push_back(static_cast<uint16_t>(kUeConfigs - 1 - free_.size()));
    }
  }

  // The entry is UeL2Config{}. kNoUeConfig: none is free.
  [[nodiscard]] uint16_t acquire() noexcept {
    if (free_.empty()) {
      return kNoUeConfig;
    }
    const uint16_t index = free_[free_.size() - 1];
    free_.pop_back();
    entries_[index].config = UeL2Config{};
    return index;
  }
  // Only until the command is written.
  UeL2Config& edit(uint16_t index) noexcept {
    GSTACK_ASSERT(!is_free(index) && "edit() of a configuration that is not acquired");
    return entries_[index].config;
  }
  void release(uint16_t index) noexcept {
    GSTACK_ASSERT(!is_free(index) && "configuration released twice");
    free_.push_back(index);
  }
  GSTACK_RT const UeL2Config& view(uint16_t index) const noexcept {
    GSTACK_ASSERT(index < kUeConfigs);
    return entries_[index].config;
  }

 private:
  bool is_free(uint16_t index) const noexcept {
    GSTACK_ASSERT(index < kUeConfigs);
    return std::find(free_.begin(), free_.end(), index) != free_.end();
  }

  // ran-slot reads one entry while ran-cp writes its neighbour.
  struct alignas(kCacheLine) Entry {
    UeL2Config config;
  };
  std::array<Entry, kUeConfigs> entries_{};
  StaticVector<uint16_t, kUeConfigs> free_;
};

struct UeCapabilities {  // what the gNB uses of UE-NR-Capability (6.4, 6.8.4)
  bool pdsch_256qam, pusch_256qam, voice_over_nr, long_drx, um_short_sn, um_long_sn, pdcp_short_sn;
  bool rohc_rtp, rohc_udp;  // profiles 0x0001, 0x0002
  uint16_t rohc_max_contexts;
  bool recommended_bit_rate, delay_budget_reporting;
  uint8_t max_mimo_layers_dl;
};

}  // namespace gstack::ran
