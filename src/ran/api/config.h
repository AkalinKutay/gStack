#pragma once

#include <cstdint>
#include <string>

#include "common/types.h"
#include "phy/api/messages.h"
#include "ran/api/types.h"

// Configuration of the cell and of the gNB (ran-protocols.md 10.3). Filled at start-up and constant
// from then on; every thread reads it.
namespace gstack::ran {

// The fields have no default values: whoever makes one of these fills in all of it.
// NOLINTBEGIN(cppcoreguidelines-pro-type-member-init)
struct TimeAlloc {  // mapping type A
  uint8_t k;        // K0 | K2
  uint8_t start_symbol, n_symbols;
};
struct RrcTimers {
  uint16_t t300_ms, t301_ms, t310_ms, t311_ms, t319_ms;
  uint8_t n310, n311;
};
struct CellConfig {
  phy::ConfigRequest phy;  // frequencies, PCI, TDD, SSB, PRACH; rrc/cell writes the mib
  uint8_t trs_count;  // the first trs_count of periodic_csi_rs are TRS, the next one is for CQI
  uint8_t band;
  Plmn plmn;
  uint32_t tac;               // 24 bits
  uint64_t nr_cell_identity;  // 36 bits
  StaticVector<Snssai, 8> slices;
  uint8_t coreset0_index, coreset0_n_rb;
  uint16_t coreset0_start_rb;                                         // PRB of the carrier (6.1)
  uint8_t search_space_zero, css_al4_candidates, css_al8_candidates;  // 0, 1, 1 (2.4)
  StaticVector<TimeAlloc, 2> pdsch_alloc;                             // in the order of SIB1 (2.2)
  StaticVector<TimeAlloc, 8> pusch_alloc;
  uint8_t pucch_resource_common;  // 1 (2.13)
  uint8_t ra_response_window_slots, ra_contention_resolution_ms, preamble_trans_max;
  uint8_t power_ramping_db;
  int16_t preamble_target_power_dbm, p0_nominal_pusch_dbm, p0_nominal_pucch_dbm;
  int16_t ss_pbch_block_power_dbm, q_rx_lev_min_dbm;
  uint16_t time_alignment_ms;                                           // timeAlignmentTimerCommon
  uint16_t default_paging_cycle_frames, si_modification_period_frames;  // 128, 256
  RrcTimers timers;
  bool ims_emergency_support;  // 6.8.5
};
struct MacConfig {
  bool ul_proactive_grant;               // 2.4
  uint8_t ul_max_cb_per_slot;            // 14 (2.4)
  uint16_t rlf_dtx_count;                // 2.12
  uint16_t pf_time_constant_ms;          // 100
  float olla_step_db, olla_target_bler;  // 0.5, 0.1 (2.9)
};
struct RrcConfig {
  uint32_t inactivity_timer_ms;            // 6.4
  uint16_t procedure_guard_ms;             // 1000 (6.6)
  float gbr_load_limit;                    // 0.7 (2.4.1)
  StaticVector<NeaId, 4> cipher_order;     // by preference (4.4)
  StaticVector<NiaId, 4> integrity_order;  // Nia0 in tests only
};
struct NgapConfig {
  IpAddress amf_address, local_address;
  uint16_t amf_port;  // 38412
  uint32_t gnb_id;
  uint8_t gnb_id_bits;  // 22-32
  std::string ran_node_name;
};
struct N3Config {
  IpAddress local_address;  // 7.3
};
// NOLINTEND(cppcoreguidelines-pro-type-member-init)

}  // namespace gstack::ran
