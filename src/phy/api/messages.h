#pragma once

#include <array>
#include <cstdint>
#include <type_traits>

#include "common/buffer/buffer_ptr.h"
#include "common/time/slot_point.h"
#include "common/types.h"

// Messages between L2 and L1 (phy.md 6.3). They travel in SPSC rings byte by byte, so every type is
// trivially copyable and of fixed size.
//
// Bit order (phy.md 6.3): in a set mask bit i, weight 2^i, stands for element i. In a bit string
// the first bit is the most significant one; in an array bit i has weight 2^(7 - i mod 8) in byte
// i / 8.
//
// Resource blocks: the name of a field says from where it counts. The fields n_* are sizes.
//   _crb  common resource block: from Point A
//   _prb  physical resource block of the bandwidth part, bwp_start_crb, of the same message
//   _vrb  virtual resource block, see FreqAlloc
namespace gstack::phy {

inline constexpr size_t kMaxPdcch = 3, kMaxDci = 16, kMaxPdsch = 8, kMaxCsiRs = 4, kMaxReserved = 8,
                        kMaxPusch = 8, kMaxPucch = 32, kMaxPrach = 4, kMaxPeriodicCsiRs = 8,
                        kMaxHarqRelease = 32, kMaxUciBytes = 32;

// --- Values of the coded uint8_t fields -------------------------------------------------------
// The values of [FAPI-M] (phy.md 0) where it has the field; dmrs_type is the number of the type.

// FreqAlloc.type: resource allocation type, TS 38.214 V17.16.0 5.1.2.2
inline constexpr uint8_t kFreqAllocBitmap = 0, kFreqAllocRange = 1;
// CsiRsPdu.type
inline constexpr uint8_t kCsiRsTracking = 0, kCsiRsNonZeroPower = 1, kCsiRsZeroPower = 2;
// CsiRsPdu.cdm_type: cdm-Type, TS 38.331 V17.18.0 6.3.2
inline constexpr uint8_t kCdmNone = 0, kCdmFd2 = 1, kCdm4Fd2Td2 = 2, kCdm8Fd2Td4 = 3;
// CsiRsPdu.density: density, TS 38.331 V17.18.0 6.3.2; half: every second CRB, even or odd ones
inline constexpr uint8_t kDensityHalfEven = 0, kDensityHalfOdd = 1, kDensityOne = 2,
                         kDensityThree = 3;
// PrachConfig.format, PrachPdu.format: preamble format, TS 38.211 V17.11.0 6.3.3.1
inline constexpr uint8_t kPrachFormatA1 = 4, kPrachFormatA2 = 5, kPrachFormatA3 = 6,
                         kPrachFormatB1 = 7, kPrachFormatB4 = 8, kPrachFormatC0 = 9,
                         kPrachFormatC2 = 10, kPrachFormatA1B1 = 11, kPrachFormatA2B2 = 12,
                         kPrachFormatA3B3 = 13;
// PrachConfig.restricted_set: restrictedSetConfig, TS 38.331 V17.18.0 6.3.2
inline constexpr uint8_t kUnrestrictedSet = 0, kRestrictedSetTypeA = 1, kRestrictedSetTypeB = 2;
// PdcchPdu.cce_reg_mapping
inline constexpr uint8_t kCceRegNonInterleaved = 0, kCceRegInterleaved = 1;
// PdcchPdu.coreset_type. The DMRS counts from the first RB of CORESET 0 and from CRB 0 in any other
// CORESET, TS 38.211 V17.11.0 7.4.1.3.2; the remark on this field in [FAPI-M] has it reversed.
inline constexpr uint8_t kCoreset0 = 0, kCoresetOther = 1;
// PdcchPdu.precoder_granularity: precoderGranularity, TS 38.331 V17.18.0 6.3.2
inline constexpr uint8_t kPrecoderRegBundle = 0, kPrecoderAllContiguousRbs = 1;
// PdschPdu.mcs_table, PuschPdu.mcs_table: TS 38.214 V17.16.0 Tables 5.1.3.1-1, -2, -3
inline constexpr uint8_t kMcsTable64Qam = 0, kMcsTable256Qam = 1, kMcsTable64QamLowSe = 2;
// PdschPdu.dmrs_type, PuschPdu.dmrs_type: the configuration type of TS 38.211 V17.11.0 7.4.1.1.2
inline constexpr uint8_t kDmrsType1 = 1, kDmrsType2 = 2;
// PdschPdu.ref_point
inline constexpr uint8_t kRefPointCrb0 = 0, kRefPointCoreset0 = 1;
// PdschPdu.vrb_context: the three mappings of TS 38.211 V17.11.0 7.3.1.6 (phy.md 2.3)
inline constexpr uint8_t kVrbDedicated = 0, kVrbCss = 1, kVrbType0Css = 2;
// PdschPdu.tb_scaling: TB scaling field of DCI format 1_0, TS 38.214 V17.16.0 Table 5.1.3.2-2
inline constexpr uint8_t kTbScaling1 = 0, kTbScalingHalf = 1, kTbScalingQuarter = 2;
// PucchPdu.group_hopping: pucch-GroupHopping, TS 38.331 V17.18.0 6.3.2
inline constexpr uint8_t kGroupHoppingNeither = 0, kGroupHoppingEnable = 1,
                         kGroupHoppingDisable = 2;

// The fields have no default values: whoever sends a message fills in all of it, and MessageType{}
// zeroes everything but the unused elements of the lists.
// NOLINTBEGIN(cppcoreguidelines-pro-type-member-init)

// --- Common types -----------------------------------------------------------------------------

// NotProcessed: L1 did not look (late request, invalid PDU, cancellation, Stop).
enum class DetState : uint8_t { Dtx, Present, NotProcessed };
// NotPresent: up to 11 bits, which are coded without a CRC.
enum class CrcStatus : uint8_t { NotPresent, Fail, Ok };
struct Detection {
  DetState state;
  float margin_db;  // 10 log10(metric / threshold); below 0: Dtx
};

// VRB 0 is the first RB of the BWP. PDSCH with kVrbCss or kVrbType0Css: the first RB of the
// CORESET, which L1 adds, so the RB_start of the DCI is copied as it is (phy.md 6.3).
struct FreqAlloc {
  uint8_t type;
  uint16_t start_vrb, n_vrb;  // range
  // Bitmap: bit string, VRB 0 first, and not the RBGs of the DCI, whose size only L2 knows. Only
  // with kVrbDedicated and without interleaving or hopping.
  std::array<uint8_t, 14> vrb_bitmap;
};
struct ReservedRe {
  uint16_t start_crb, n_rb;
  uint16_t symbol_mask;  // OFDM symbols 0-13 of the slot
  uint16_t re_mask;      // subcarriers 0-11 of an RB
};

// --- Configuration ----------------------------------------------------------------------------

struct TddPattern {
  uint8_t period_slots, dl_slots, dl_symbols, ul_slots, ul_symbols;
};
struct CsiRsPdu {
  uint16_t start_crb, n_rb;
  uint8_t type;
  uint8_t row;           // TS 38.211 V17.11.0 Table 7.4.1.5.3-1
  uint16_t freq_bitmap;  // bit i: b_i of TS 38.211 V17.11.0 7.4.1.5.3
  uint8_t l0, l1, cdm_type, density;
  uint16_t scrambling_id;
  float power_offset_db;
};
struct PeriodicCsiRs {
  CsiRsPdu pdu;
  uint16_t period_slots, offset_slots;
};
struct SsbConfig {
  uint8_t period_ms;
  uint8_t position_bitmap;  // bit string of ssb-PositionsInBurst, SSB 0 first
  uint8_t half_frame;
  uint16_t offset_to_point_a;  // RBs of 15 kHz
  uint8_t k_ssb;               // subcarriers of 15 kHz, 0-23
  uint32_t mib;                // first BCCH-BCH message, see SsbPdu
  float pss_offset_db;
};
struct PrachConfig {
  uint8_t config_index, format, zcz_config, n_fdm, restricted_set, scs_mu;
  uint16_t root_sequence_index;
  uint16_t freq_start_crb;  // first RB of occasion 0: start of the UL BWP + msg1-FrequencyStart
};

struct ConfigRequest {
  uint16_t phys_cell_id;
  uint32_t dl_carrier_center_arfcn, ul_carrier_center_arfcn;  // f0; equal in TDD
  uint32_t dl_point_a_arfcn, ul_point_a_arfcn;                // subcarrier 0 of CRB 0
  uint32_t ssb_arfcn;                                         // subcarrier 120 of the SSB (SS_REF)
  uint16_t offset_to_carrier;  // from Point A to the first usable RB, RBs of 30 kHz
  uint16_t carrier_n_rb;       // 51 | 106
  uint8_t scs_mu;              // 1
  uint32_t sample_rate_hz;
  uint16_t fft_size;
  uint8_t n_tx, n_rx;       // 1, 1 (tests: n_rx = 2)
  uint32_t n_ta_offset_tc;  // 25600
  uint8_t dl_lead_slots;
  uint8_t dmrs_type_a_position;  // 2 | 3
  TddPattern tdd;
  SsbConfig ssb;
  PrachConfig prach;
  StaticVector<PeriodicCsiRs, kMaxPeriodicCsiRs> periodic_csi_rs;
  float dl_rms_dbfs;
  uint16_t max_ue;
  uint8_t ul_harq_processes;    // 16
  uint8_t ldpc_max_iterations;  // 8; L1 lowers the limit under overload (phy.md 5.4)
};

// --- DL requests ------------------------------------------------------------------------------

struct SsbPdu {
  uint8_t block_index;
  uint32_t mib;  // 24-bit string, first bit a_0 at 2^23; L1 writes the SFN field
};
struct DciPdu {
  uint16_t rnti, scrambling_id, scrambling_rnti;
  uint8_t cce_index, aggregation_level;
  float power_offset_db;
  uint16_t payload_bits;
  // Bit string. At most 140 bits: K_IL,max 164 less 24 CRC bits, TS 38.212 V17.13.0 5.3.1.1.
  std::array<uint8_t, 18> payload;
};
struct PdcchPdu {
  uint16_t bwp_start_crb, bwp_size;
  uint8_t start_symbol, n_symbols;
  // The 45-bit string frequencyDomainResources: group g of 6 RBs has weight 2^(44 - g); group 0
  // starts at CRB 6 * ceil(bwp_start_crb / 6), TS 38.213 V17.14.0 10.1.
  // Ignored for kCoreset0: CORESET 0 is the bwp_size RBs from bwp_start_crb on.
  uint64_t freq_domain_bitmap;
  uint8_t cce_reg_mapping, reg_bundle_size, interleaver_size;
  uint16_t shift_index;
  uint8_t coreset_type;
  uint8_t precoder_granularity;
  StaticVector<DciPdu, kMaxDci> dci;
};
struct PdschPdu {
  uint16_t rnti, pdu_index;
  bool new_data;  // true: L1 checks the TB size and base graph (phy.md 2.3)
  uint16_t bwp_start_crb, bwp_size;
  uint8_t mcs_index, mcs_table, qam_order;
  uint16_t code_rate_x10240;
  uint8_t rv;
  uint32_t tb_size_bytes;
  uint8_t tb_scaling;       // not kTbScaling1 only for RA-RNTI and P-RNTI
  uint8_t ldpc_base_graph;  // 1 | 2
  uint32_t tbs_lbrm_bytes;  // 0 is invalid in DL (phy.md 4.1)
  uint16_t data_scrambling_id;
  uint8_t n_layers;           // 1
  uint8_t ref_point;          // kRefPointCoreset0: only Type0-PDCCH CSS with SI-RNTI
  uint16_t dmrs_symbol_mask;  // OFDM symbols 0-13 of the slot
  uint8_t dmrs_type;
  uint16_t dmrs_scrambling_id;
  uint8_t n_scid, n_cdm_groups_no_data;
  uint16_t dmrs_ports;  // set mask: bit p is port 1000 + p; n_layers bits are set
  FreqAlloc freq;
  bool vrb_interleaved;
  uint8_t vrb_bundle_size;  // 2 | 4
  uint8_t vrb_context;
  uint16_t coreset_start_prb;  // first RB of the CORESET (css, type0_css)
  uint16_t n_bwp_init_rb;      // size of CORESET 0, without one of the initial DL BWP (both css)
  uint8_t start_symbol, n_symbols;
  bool rate_match_ssb;
  StaticVector<ReservedRe, kMaxReserved> reserved;  // CSI-RS, ZP CSI-RS, CORESET
  float power_offset_db;
};
struct DlTtiRequest {
  SlotPoint slot;
  StaticVector<SsbPdu, 1> ssb;              // mandatory in an SSB slot
  StaticVector<PdcchPdu, kMaxPdcch> pdcch;  // DL assignments
  StaticVector<PdschPdu, kMaxPdsch> pdsch;
  StaticVector<CsiRsPdu, kMaxCsiRs> csi_rs;  // aperiodic ones only
};
struct TxTb {
  uint16_t pdu_index;  // of the PdschPdu
  BufferRef tb;        // len = tb_size_bytes: no TB CRC; bit string
};
struct TxDataRequest {
  SlotPoint slot;
  StaticVector<TxTb, kMaxPdsch> tbs;
};
struct UlDciRequest {
  SlotPoint slot;  // in which the DCI is sent
  StaticVector<PdcchPdu, kMaxPdcch> pdcch;
};
// One ring element, so L1 never sees half a slot.
struct DlSlotRequest {
  DlTtiRequest dl_tti;
  UlDciRequest ul_dci;
  TxDataRequest tx_data;
};

// --- UL requests ------------------------------------------------------------------------------

struct PuschUci {
  uint16_t harq_bits, csi1_bits, csi2_bits;  // harq_bits follows the UL DAI
  // Indices, TS 38.213 V17.14.0 9.3. With CSI part 1 the first one counts even without HARQ-ACK
  // bits, because resource elements are reserved for them (phy.md 3.3).
  uint8_t beta_offset_harq, beta_offset_csi1, beta_offset_csi2;
  uint8_t alpha_scaling;  // 0-3: 0.5, 0.65, 0.8, 1
};
struct PuschPdu {
  uint32_t handle;
  uint16_t rnti;
  uint8_t harq_id;
  bool new_data;
  uint16_t bwp_start_crb, bwp_size;
  uint8_t mcs_index, mcs_table, qam_order, rv;
  uint16_t code_rate_x10240;
  uint32_t tb_size_bytes;
  uint8_t ldpc_base_graph;  // 1 | 2
  uint32_t tbs_lbrm_bytes;  // 0: no limited buffer rate matching (phy.md 4.1)
  uint16_t data_scrambling_id;
  uint16_t dmrs_symbol_mask;  // OFDM symbols 0-13 of the slot
  uint8_t dmrs_type;
  uint16_t dmrs_scrambling_id;
  uint8_t n_scid, n_cdm_groups_no_data;
  uint16_t dmrs_ports;  // set mask: bit p is port p; one bit is set
  FreqAlloc freq;
  uint8_t start_symbol, n_symbols;
  bool freq_hopping;        // within the slot
  uint16_t second_hop_prb;  // first RB of the second hop, (start_vrb + offset) mod bwp_size
  PuschUci uci;
};
struct PucchPdu {
  uint32_t handle;
  uint16_t rnti;
  uint8_t format;
  uint16_t bwp_start_crb, bwp_size;
  uint16_t start_prb;
  uint16_t n_rb;  // format 2: what the UE really uses (phy.md 3.4); else 1
  uint8_t start_symbol, n_symbols;
  bool freq_hopping;        // within the slot
  uint16_t second_hop_prb;  // secondHopPRB: first RB of the second hop
  uint8_t group_hopping;
  uint16_t hopping_id;
  uint8_t initial_cyclic_shift, occ_index;
  uint16_t data_scrambling_id, dmrs_scrambling_id;
  uint8_t sr_bits;  // formats 0 and 1: 0 | 1; format 2: ceil(log2(K + 1))
  uint16_t harq_bits, csi1_bits, csi2_bits;
};
struct PrachPdu {
  uint8_t format, start_symbol, n_occasions_time;
  uint8_t fd_occasion;  // n_RA: 12 * n_RA RBs above PrachConfig.freq_start_crb
};
// L1 drops the soft buffer and the tb_ul block of these processes (phy.md 6.1).
struct HarqRelease {
  uint16_t rnti, harq_mask;
};
struct UlTtiRequest {
  SlotPoint slot;
  SlotPoint pusch_due;                      // tick that needs the PUSCH results; unused without one
  StaticVector<PuschPdu, kMaxPusch> pusch;  // by priority: Msg3, those with UCI, the rest
  StaticVector<PucchPdu, kMaxPucch> pucch;
  StaticVector<PrachPdu, kMaxPrach> prach;
  StaticVector<HarqRelease, kMaxHarqRelease> harq_release;  // handled before the PDUs
};

// --- Control requests -------------------------------------------------------------------------

struct PhyControlRequest {
  enum class Type : uint8_t { Config, Start, Stop } type;
  ConfigRequest config;  // Config only
};

// --- L1 -> L2 indications ---------------------------------------------------------------------

enum class ErrorCode : uint8_t {  // phy.md 6.4
  Ok,
  InvalidState,
  InvalidConfig,
  SfnOutOfSync,
  MsgSlotErr,
  BchMissing,
  InvalidSfn,
  UlDciErr,
  TxErr,
  LateRequest,
  InvalidPdu,
  PoolExhausted,
  SlotMissed
};
enum class MessageId : uint8_t { Config, Start, Stop, DlTti, UlDci, TxData, UlTti };

struct SlotIndication {       // the slot on air is PhyIndication.slot
  SlotPoint target;           // the slot to schedule: slot + dl_lead_slots + 1
  uint64_t air_start_sample;  // of that slot, RX sample count
  uint64_t mono_ns;           // when the tick was made, CLOCK_MONOTONIC
};
struct CrcEntry {
  uint32_t handle;
  uint16_t rnti;
  uint8_t harq_id;
  bool tb_ok;
  Detection pusch;    // unless Present, nothing was combined or decoded
  bool deadline_hit;  // code blocks were left undecoded at the deadline (phy.md 5.4)
  uint8_t n_cb;
  uint16_t cb_ok_mask;
  uint8_t ldpc_iterations;  // the largest of all code blocks
  float sinr_db, rsrp_dbfs, rssi_dbfs, cfo_hz;
  int32_t timing_offset_ns;
};
struct RxDataEntry {  // only for tb_ok
  uint32_t handle;
  uint16_t rnti;
  uint8_t harq_id;
  BufferRef tb;  // len = tb_size_bytes of the PDU: no TB CRC; bit string
};
struct UciPart {                // parts that are coded separately differ in their confidence
  uint16_t bit_offset, n_bits;  // in UciEntry.payload; n_bits = 0: no such part
  CrcStatus crc;
  Detection detection;
};
struct UciEntry {
  uint32_t handle;
  uint16_t rnti;
  enum class Source : uint8_t { PucchF0, PucchF1, PucchF2, Pusch } source;
  UciPart harq, sr, csi1, csi2;               // 1: ACK, positive SR
  std::array<uint8_t, kMaxUciBytes> payload;  // bit string
  float sinr_db, rssi_dbfs;
  int32_t timing_offset_ns;
};
struct RachEntry {  // PhyIndication.slot: where the preamble starts
  uint8_t start_symbol, fd_occasion, preamble_index;
  uint16_t timing_advance;
  float snr_db, power_dbfs;
};
enum class PduType : uint8_t { None, ConfigField, Ssb, Pdcch, Pdsch, CsiRs, Pusch, Pucch, Prach };
struct ErrorIndication {
  MessageId message;
  ErrorCode code;
  PduType pdu_type;  // what pdu names; None: the whole message
  uint16_t rnti;     // of the PDU or DCI, else 0
  // Pusch, Pucch: handle. Pdsch: pdu_index. Pdcch: 256 * position in pdcch + position in dci.
  // Ssb, CsiRs, Prach: position in the list. ConfigField: the field of ConfigRequest, from 1.
  uint32_t pdu;
};
struct ControlResponse {
  MessageId message;  // Config, Start or Stop
  ErrorCode code;
};

struct PhyIndication {
  enum class Type : uint8_t { Slot, Crc, RxData, Uci, Rach, Error, Control } type;
  SlotPoint slot;  // to which the event belongs
  union {
    SlotIndication slot_tick;
    CrcEntry crc;
    RxDataEntry rx_data;
    UciEntry uci;
    RachEntry rach;
    ErrorIndication error;
    ControlResponse control;
  };
};
// NOLINTEND(cppcoreguidelines-pro-type-member-init)

static_assert(std::is_trivially_copyable_v<PhyIndication> && sizeof(PhyIndication) <= 128);
static_assert(std::is_trivially_copyable_v<DlSlotRequest>);
static_assert(std::is_trivially_copyable_v<UlTtiRequest>);
static_assert(std::is_trivially_copyable_v<PhyControlRequest>);

}  // namespace gstack::phy
