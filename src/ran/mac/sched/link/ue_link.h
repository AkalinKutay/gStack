#pragma once

#include <array>
#include <cstdint>
#include <optional>

#include "common/rt/rt_path.h"
#include "common/time/slot_point.h"
#include "phy/api/messages.h"
#include "ran/api/config.h"
#include "ran/api/types.h"
#include "ran/api/ue_config.h"
#include "ran/mac/harq/harq.h"
#include "ran/mac/pdu/ul_pdu.h"
#include "ran/mac/sched/link/outer_loop.h"
#include "ran/mac/sched/link/power_control.h"

namespace gstack::ran {

struct LinkParams {  // of the cell
  float olla_step_db, olla_target_bler;
  // What P0 is meant to give at the receiver (6.1)
  float pusch_p0_sinr_db, pucch_p0_sinr_db;
  uint16_t carrier_n_rb;
};
LinkParams make_link_params(const CellConfig& cell, const MacConfig& mac) noexcept;

// Link adaptation of one UE: MCS, aggregation level, TPC commands and the power that is left
// (ran-protocols.md 2.9, 2.4).
class UeLink {
 public:
  UeLink(const LinkParams& params, const UeL2Config& config) noexcept;
  // The next configuration of the same UE
  GSTACK_RT void set_config(const UeL2Config& config) noexcept;
  // The UE has forgotten its TPC commands (TS 38.213 V17.14.0 7.1.1, 7.2.1) and what it reported,
  // and may be in a much worse place. Without its CSI resources nothing else would tell: at most
  // 0 dB, as before the first CQI (2.9).
  GSTACK_RT void on_mac_reset() noexcept;
  // It is back after a random access, which has set its PUSCH power anew (7.1.1), and may be in
  // another place, too. has_cqi: it still sends CQIs. Then the next one is due within its period
  // and the offset of the outer loop, which tells how this UE reports, stays good.
  GSTACK_RT void on_random_access(bool has_cqi) noexcept;

  // --- What L1 reports ---------------------------------------------------------------------------

  // After Harq::on_crc() and Harq::on_uci()
  GSTACK_RT void on_pusch(const CrcResult& result, const phy::CrcEntry& crc) noexcept;
  GSTACK_RT void on_uci(const UciResult& result, const phy::UciEntry& uci) noexcept;
  // harq_id: of the TB with the report. The UE has computed it for the first PUSCH of the TB.
  GSTACK_RT void on_power_headroom(const PowerHeadroom& phr, uint8_t harq_id) noexcept;

  // --- DL ----------------------------------------------------------------------------------------

  GSTACK_RT uint8_t dl_mcs(McsTable table) const noexcept;
  GSTACK_RT void on_dl_sent(uint8_t harq_id, McsTable table, uint8_t mcs) noexcept;
  // The lowest one of 2, 4 and 8 that the UE should decode, or after a missed DCI the next one.
  // Many losses are no matter of the level, for example a PUCCH that was not heard, so more would
  // only take the CCEs of the others: a raised level has at most half of the n_cce of the CORESET.
  // Before the first CQI the level is a guess, and then the raised one may be too high for that.
  GSTACK_RT uint8_t aggregation_level(uint16_t payload_bits, uint32_t n_cce) const noexcept;
  // In the CORESET of the UE search space
  GSTACK_RT uint8_t aggregation_level(uint16_t payload_bits) const noexcept;
  // TPC field of a DL DCI for a HARQ-ACK in the UL slot
  GSTACK_RT uint8_t pucch_tpc(SlotPoint ack_slot) noexcept;

  // --- UL ----------------------------------------------------------------------------------------

  // TPC field of a grant for the slot; before ul_mcs(), which counts on it
  // n_sharing: UEs with UL data, at most as many as a slot has places. The power of this one should
  // reach for its share of the carrier.
  GSTACK_RT uint8_t pusch_tpc(SlotPoint ul_slot, float n_sharing) noexcept;
  GSTACK_RT uint8_t ul_mcs(McsTable table, SlotPoint ul_slot) const noexcept;
  // PRBs that the UE has the power for; at least 1
  GSTACK_RT uint16_t max_ul_prbs(McsTable table, uint8_t mcs) const noexcept;
  // Of a new TB or, with new_data = false, a repetition: with its own MCS, or that of the TB if it
  // has no code rate
  GSTACK_RT void on_ul_sent(uint8_t harq_id, bool new_data, McsTable table, uint8_t mcs,
                            uint16_t n_rb, SlotPoint ul_slot) noexcept;

  GSTACK_RT float dl_offset_db() const noexcept { return dl_.offset_db(); }
  GSTACK_RT float ul_offset_db() const noexcept { return ul_.offset_db(); }
  GSTACK_RT std::optional<float> pusch_sinr_db() const noexcept { return pusch_.sinr_db(); }
  GSTACK_RT std::optional<float> pucch_sinr_db() const noexcept { return pucch_.sinr_db(); }

 private:
  void on_contact(const LinkEffect& effect) noexcept;
  void on_cqi(uint8_t cqi, bool in_doubt) noexcept;
  float tf_db(McsTable table, uint8_t mcs) const noexcept {
    return config_->pusch.delta_mcs ? delta_tf_db(table, mcs) : 0.0F;
  }

  struct Pusch {  // of a process
    float tf_db;  // of the last one
    // Of the first one of the TB: with all commands up to then
    float first_tf_db;
    uint16_t first_n_rb;
    int32_t first_commands_db;
  };

  const LinkParams& params_;
  const UeL2Config* config_;
  OuterLoop dl_, ul_;
  std::optional<uint8_t> cqi_;           // the one in use
  std::optional<uint8_t> doubtful_cqi_;  // of the last report, if it was in doubt
  PowerLoop pusch_, pucch_;
  std::array<Pusch, kMaxHarq> sent_{};
  int32_t commands_db_ = 0;  // sum of all TPC commands for the PUSCH
  // Power left for a PUSCH of one PRB with Delta_TF = 0, once all commands are applied
  std::optional<float> headroom_db_;
  std::optional<SlotPoint> last_pusch_;
  bool is_raised_ = false;  // the aggregation level, after a missed DCI
  uint8_t heard_ = 0;
};

}  // namespace gstack::ran
