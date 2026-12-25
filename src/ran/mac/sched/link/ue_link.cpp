#include "ran/mac/sched/link/ue_link.h"

#include <algorithm>
#include <bit>
#include <cmath>

namespace gstack::ran {
namespace {

// Before the first CQI and the first PUSCH: QPSK, which also Msg3 and Msg4 needed
constexpr float kFirstSinrDb = 0;
// CQI 0, out of range: below the first one
constexpr float kNoCqiDb = -3;
// How far the outer loop may go beyond what the lowest and the highest MCS need
constexpr float kBelowDb = 3, kAboveDb = 1;
constexpr int32_t kSilentSlots = 400;  // 200 ms (2.9)
// Power for so many PRBs is not spent on reaching the SINR that P0 is meant to give.
constexpr float kKeptPrbs = 8;
// A UE that cannot fill the carrier: its power carries more bits in many PRBs than in a high SINR.
constexpr float kWeakSinrDb = 0;
constexpr uint8_t kHeardToLower = 40;  // results in a row until the aggregation level is as before

// Noise power in one PRB, 360 kHz, for a noise figure of 10 dB (6.1): -174 + 55.6 + 10
constexpr float kNoiseDbm = -108.4F;
constexpr float kScsDb = 3.0F;  // 10 log10(2^mu), TS 38.213 V17.14.0 7.1.1

float db(float ratio) noexcept { return 10.0F * std::log10(ratio); }

}  // namespace

LinkParams make_link_params(const CellConfig& cell, const MacConfig& mac) noexcept {
  return {
      .olla_step_db = mac.olla_step_db,
      .olla_target_bler = mac.olla_target_bler,
      .pusch_p0_sinr_db = static_cast<float>(cell.p0_nominal_pusch_dbm) + kScsDb - kNoiseDbm,
      .pucch_p0_sinr_db = static_cast<float>(cell.p0_nominal_pucch_dbm) + kScsDb - kNoiseDbm,
      .carrier_n_rb = cell.phy.carrier_n_rb,
  };
}

UeLink::UeLink(const LinkParams& params, const UeL2Config& config) noexcept
    : params_(params),
      config_(&config),
      dl_(params.olla_step_db, params.olla_target_bler),
      ul_(params.olla_step_db, params.olla_target_bler) {
  dl_.set_sinr(kFirstSinrDb);
  ul_.set_sinr(kFirstSinrDb);
  set_config(config);
}

void UeLink::set_config(const UeL2Config& config) noexcept {
  config_ = &config;
  const McsTable dl = config.pdsch.mcs_table;
  const McsTable ul = config.pusch.mcs_table;
  dl_.set_range(mcs_sinr_db(dl, 0) - kBelowDb, mcs_sinr_db(dl, max_mcs(dl)) + kAboveDb);
  ul_.set_range(mcs_sinr_db(ul, 0) - tf_db(ul, 0) - kBelowDb,
                mcs_sinr_db(ul, max_mcs(ul)) - tf_db(ul, max_mcs(ul)) + kAboveDb);
}

void UeLink::on_mac_reset() noexcept {
  on_random_access(false);
  ul_.start_over(kFirstSinrDb);
  pucch_ = {};
  headroom_db_.reset();
  is_raised_ = false;
}

void UeLink::on_random_access(bool has_cqi) noexcept {
  pusch_ = {};
  ul_.set_sinr(kFirstSinrDb);
  // The last CQI may have come from the bad place already.
  const float sinr_db = std::min(kFirstSinrDb, dl_.sinr_db() - dl_.offset_db());
  if (has_cqi) {
    dl_.set_sinr(sinr_db);
  } else {
    dl_.start_over(sinr_db);
  }
  cqi_.reset();
  doubtful_cqi_.reset();
}

// --- What L1 reports -----------------------------------------------------------------------------

void UeLink::on_contact(const LinkEffect& effect) noexcept {
  if (effect.raise_al) {
    is_raised_ = true;
    heard_ = 0;
  } else if (effect.contact == Contact::Heard && is_raised_ && ++heard_ == kHeardToLower) {
    is_raised_ = false;
  }
}

void UeLink::on_pusch(const CrcResult& result, const phy::CrcEntry& crc) noexcept {
  on_contact(result.effect);
  if (crc.pusch.state != phy::DetState::Present) {
    return;
  }
  last_pusch_ = result.slot;
  pusch_.on_sinr(result.slot, crc.sinr_db - sent_[result.harq_id].tf_db);
  ul_.set_sinr(*pusch_.sinr_db());
  ul_.on_result(result.harq_id, result.effect.olla);
}

// The bits of a report in doubt may have moved, 7 to 14 for example (2.9). A lower CQI does no harm
// until the next report, and two times the same one is no accident.
void UeLink::on_cqi(uint8_t cqi, bool in_doubt) noexcept {
  const bool is_believed = !in_doubt || (cqi_ && cqi < *cqi_) || doubtful_cqi_ == cqi;
  doubtful_cqi_ = in_doubt ? std::optional(cqi) : std::nullopt;
  if (is_believed) {
    cqi_ = cqi;
    const McsTable table = config_->csi.cqi_table;
    dl_.set_sinr(cqi == 0 ? cqi_sinr_db(table, 1) + kNoCqiDb : cqi_sinr_db(table, cqi));
  }
}

void UeLink::on_uci(const UciResult& result, const phy::UciEntry& uci) noexcept {
  on_contact(result.effect);
  if (result.cqi) {
    on_cqi(*result.cqi, result.cqi_in_doubt);
  }
  for (const UciResult::Ack& ack : result.acks) {
    dl_.on_result(ack.harq_id, ack.olla);
  }
  const auto is_present = [](const phy::UciPart& part) {
    return part.n_bits != 0 && part.detection.state == phy::DetState::Present;
  };
  if (uci.source != phy::UciEntry::Source::Pusch &&
      (is_present(uci.harq) || is_present(uci.sr) || is_present(uci.csi1))) {
    pucch_.on_sinr(result.slot, uci.sinr_db);
  }
}

void UeLink::on_power_headroom(const PowerHeadroom& phr, uint8_t harq_id) noexcept {
  GSTACK_ASSERT(harq_id < kMaxHarq);
  const Pusch& pusch = sent_[harq_id];
  if (pusch.first_n_rb == 0) {
    return;  // Msg3 of the UE, which was not granted here
  }
  headroom_db_ = static_cast<float>(phr.ph_db) + db(pusch.first_n_rb) + pusch.first_tf_db -
                 static_cast<float>(commands_db_ - pusch.first_commands_db);
}

// --- DL ------------------------------------------------------------------------------------------

uint8_t UeLink::dl_mcs(McsTable table) const noexcept { return highest_mcs(table, dl_.sinr_db()); }

void UeLink::on_dl_sent(uint8_t harq_id, McsTable table, uint8_t mcs) noexcept {
  dl_.on_sent(harq_id, mcs >= dl_mcs(table));
}

uint8_t UeLink::aggregation_level(uint16_t payload_bits, uint32_t n_cce) const noexcept {
  uint32_t level = 2;
  while (level < 8 && dci_sinr_db(payload_bits, level) > dl_.sinr_db()) {
    level *= 2;
  }
  const bool can_rise = is_raised_ && level < 8 && (!cqi_ || 2 * level <= n_cce / 2);
  return static_cast<uint8_t>(can_rise ? 2 * level : level);
}
uint8_t UeLink::aggregation_level(uint16_t payload_bits) const noexcept {
  const PdcchConfig& pdcch = config_->pdcch;
  return aggregation_level(
      payload_bits,
      static_cast<uint32_t>(std::popcount(pdcch.coreset_rb_bitmap)) * pdcch.coreset_symbols);
}

uint8_t UeLink::pucch_tpc(SlotPoint ack_slot) noexcept {
  const float target = params_.pucch_p0_sinr_db + static_cast<float>(config_->pucch.p0_ue_db);
  const float sinr = pucch_.sinr_db().value_or(target);
  return pucch_.command(ack_slot, target - sinr, sinr - target);
}

// --- UL ------------------------------------------------------------------------------------------

// The SINR may be anywhere between what P0 is meant to give and what the highest MCS needs. It goes
// up while the UE could fill the whole carrier with that power, and down if it could not. A UE that
// could not even fill its share with P0 goes below it: with little power there is more in PRBs than
// in SINR. But PRBs that others would take are worth more with a high SINR.
uint8_t UeLink::pusch_tpc(SlotPoint ul_slot, float n_sharing) noexcept {
  float lowest = params_.pusch_p0_sinr_db + static_cast<float>(config_->pusch.p0_ue_db);
  if (headroom_db_ && pusch_.sinr_db()) {
    // With all its power spread over its share of the carrier
    const float widest =
        *pusch_.sinr_db() + *headroom_db_ - db(params_.carrier_n_rb) + db(n_sharing);
    lowest = std::min(lowest, std::max(kWeakSinrDb, widest));
  }
  const McsTable table = config_->pusch.mcs_table;
  const float highest = std::max(
      lowest, mcs_sinr_db(table, max_mcs(table)) - tf_db(table, max_mcs(table)) + kAboveDb);
  const float sinr = pusch_.sinr_db().value_or(lowest);
  float below = lowest - sinr;
  float above = sinr - highest;
  if (headroom_db_) {
    const float spare = *headroom_db_ - db(params_.carrier_n_rb);
    below =
        std::max(std::min(below, *headroom_db_ - db(kKeptPrbs)), std::min(highest - sinr, spare));
    above = std::max(above, std::min(sinr - lowest, -spare));
  }
  const uint8_t field = pusch_.command(ul_slot, below, above);
  commands_db_ += kTpcDb[field];
  if (headroom_db_) {
    *headroom_db_ -= static_cast<float>(kTpcDb[field]);
  }
  return field;
}

uint8_t UeLink::ul_mcs(McsTable table, SlotPoint ul_slot) const noexcept {
  // Less power is certain to come, more only if the UE has it.
  const float coming = std::min(0.0F, static_cast<float>(pusch_.pending_db()));
  const uint8_t mcs = highest_mcs(table, ul_.sinr_db() + coming, config_->pusch.delta_mcs);
  // Below 0: so long ago that the slot numbers have turned round.
  const int32_t age = last_pusch_ ? slot_distance(ul_slot, *last_pusch_) : 0;
  const bool silent = age > kSilentSlots || age < 0;
  return silent && mcs != 0 ? static_cast<uint8_t>(mcs - 1) : mcs;
}

uint16_t UeLink::max_ul_prbs(McsTable table, uint8_t mcs) const noexcept {
  if (!headroom_db_) {
    return params_.carrier_n_rb;
  }
  const float n_rb = std::pow(10.0F, (*headroom_db_ - tf_db(table, mcs)) / 10.0F);
  return static_cast<uint16_t>(std::clamp(n_rb, 1.0F, static_cast<float>(params_.carrier_n_rb)));
}

void UeLink::on_ul_sent(uint8_t harq_id, bool new_data, McsTable table, uint8_t mcs, uint16_t n_rb,
                        SlotPoint ul_slot) noexcept {
  GSTACK_ASSERT(harq_id < kMaxHarq);
  Pusch& pusch = sent_[harq_id];
  pusch.tf_db = tf_db(table, mcs);
  if (new_data) {
    ul_.on_sent(harq_id, mcs >= ul_mcs(table, ul_slot));
    pusch.first_tf_db = pusch.tf_db;
    pusch.first_n_rb = n_rb;
    pusch.first_commands_db = commands_db_;
  }
}

}  // namespace gstack::ran
