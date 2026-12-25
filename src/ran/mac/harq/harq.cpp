#include "ran/mac/harq/harq.h"

#include <algorithm>

namespace gstack::ran {
namespace {

bool bit_of(const phy::UciEntry& uci, const phy::UciPart& part, uint32_t bit) noexcept {
  const uint32_t at = part.bit_offset + bit;
  GSTACK_ASSERT(bit < part.n_bits && at < 8 * phy::kMaxUciBytes);
  return (uint32_t{uci.payload[at / 8]} >> (7 - at % 8) & 1U) != 0;
}

// State of a part of the UCI; a CRC that fails says as little as no signal (phy.md 6.3).
phy::DetState state_of(const phy::UciPart& part) noexcept {
  const bool failed =
      part.detection.state == phy::DetState::Present && part.crc == phy::CrcStatus::Fail;
  return failed ? phy::DetState::Dtx : part.detection.state;
}

}  // namespace

Harq::Harq() {
  for (size_t i = 0; i < entities_.size(); ++i) {
    const bool is_ue = i < kMaxUe;
    entities_[i].emplace(
        HarqOwner{.kind = is_ue ? HarqOwner::Kind::Ue : HarqOwner::Kind::RandomAccess,
                  .index = static_cast<uint16_t>(is_ue ? i : i - kMaxUe)},
        releases_);
  }
  for (size_t i = 0; i < kRecords; ++i) {
    records_[i].handle = static_cast<uint32_t>(i);
    free_.push_back(static_cast<uint16_t>(kRecords - 1 - i));
  }
}

HarqEntity& Harq::ue(UeIndex index) noexcept {
  GSTACK_ASSERT(static_cast<size_t>(index) < kMaxUe);
  return *entities_[static_cast<size_t>(index)];
}
HarqEntity& Harq::ra(size_t index) noexcept {
  GSTACK_ASSERT(index < kMaxRaHarq);
  return *entities_[kMaxUe + index];
}

// --- Records -----------------------------------------------------------------------------------

std::optional<uint32_t> Harq::expect(const UlExpectation& expectation) noexcept {
  HarqEntity& entity = *expectation.entity;
  if (free_.empty()) {
    ++counters_.no_record;
    if (expectation.pusch) {
      count(entity.on_pusch(expectation.harq_id, {phy::DetState::NotProcessed, false, false}),
            true);
    }
    skip(entity, {expectation.acks.data(), expectation.acks.size()});
    return std::nullopt;
  }
  const uint16_t index = free_[free_.size() - 1];
  free_.pop_back();
  Record& record = records_[index];
  record.expected = expectation;
  record.life = entity.life();
  record.ul_seq = expectation.pusch ? entity.ul_seq(expectation.harq_id) : 0;
  record.handle += uint32_t{1} << kIndexBits;  // wraps after 2^23 uses
  record.crc_due = expectation.pusch;
  record.uci_due = !expectation.pusch || expectation.harq_bits != 0 || expectation.csi;
  record.data_due = record.pool_exhausted = record.grant_lost = record.data_wanted = false;
  return record.handle;
}

void Harq::skip(HarqEntity& entity, std::span<const AckBit> acks) noexcept {
  for (const AckBit& ack : acks) {
    count(entity.on_ack(ack.harq_id, HarqEntity::AckState::NotProcessed, false), false);
  }
}

Harq::Record* Harq::find(uint32_t handle) noexcept {
  Record& record = records_[handle % kRecords];
  const bool open = record.crc_due || record.uci_due || record.data_due;
  if (record.handle != handle || !open) {
    ++counters_.unknown_handle;
    return nullptr;
  }
  return &record;
}

void Harq::close_if_done(Record& record) noexcept {
  if (!record.crc_due && !record.uci_due && !record.data_due) {
    free_.push_back(static_cast<uint16_t>(record.handle % kRecords));
  }
}

// The PUSCH of the record is still the one that its process waits for.
bool Harq::is_current(const Record& record) const noexcept {
  const HarqEntity& entity = *record.expected.entity;
  return record.life == entity.life() && record.ul_seq == entity.ul_seq(record.expected.harq_id);
}

void Harq::count(const HarqEntity::Step& step, bool ul) noexcept {
  (ul ? counters_.ul_given_up : counters_.dl_given_up) += step.given_up ? 1U : 0U;
  counters_.not_processed += step.not_processed ? 1U : 0U;
}

// --- Results -----------------------------------------------------------------------------------

CrcResult Harq::on_crc(const phy::CrcEntry& crc) noexcept {
  CrcResult result{};
  Record* record = find(crc.handle);
  if (record == nullptr || !record->crc_due) {
    return result;
  }
  record->crc_due = false;
  record->data_due = crc.tb_ok;
  const UlExpectation& expected = record->expected;
  if (is_current(*record)) {
    HarqEntity& entity = *expected.entity;
    // The UCI of this PUSCH may come later, when the process has gone on.
    record->grant_lost = entity.grant_lost(expected.harq_id);
    record->data_wanted = crc.tb_ok;
    const HarqEntity::Step step = entity.on_pusch(
        expected.harq_id, {.detected = crc.pusch.state,
                           .tb_ok = crc.tb_ok,
                           .cut_short = crc.deadline_hit || record->pool_exhausted});
    count(step, true);

    result.entity = &entity;
    result.harq_id = expected.harq_id;
    result.slot = expected.slot;
    result.tb_ok = crc.tb_ok;
    result.given_up = step.given_up;
    result.grant_lost = record->grant_lost;
    result.effect.olla = step.olla;
    if (crc.pusch.state == phy::DetState::Present) {
      result.effect.contact = Contact::Heard;
    } else if (crc.pusch.state == phy::DetState::Dtx && !record->grant_lost) {
      result.effect.contact = Contact::Missed;
      result.effect.raise_al = true;
    }
  } else {
    ++counters_.stale;
  }
  close_if_done(*record);
  return result;
}

RxDataResult Harq::on_rx_data(const phy::RxDataEntry& data) noexcept {
  Record* record = find(data.handle);
  if (record == nullptr || !record->data_due) {
    return {};
  }
  record->data_due = false;
  const UlExpectation& expected = record->expected;
  // L1 writes it directly after the CrcEntry, but a command may have come between them.
  const bool wanted = record->data_wanted && record->life == expected.entity->life();
  const RxDataResult result{.entity = wanted ? expected.entity : nullptr, .slot = expected.slot};
  close_if_done(*record);
  return result;
}

UciResult Harq::on_uci(const phy::UciEntry& uci) noexcept {
  UciResult result{};
  Record* record = find(uci.handle);
  if (record == nullptr || !record->uci_due) {
    return result;
  }
  record->uci_due = false;
  const UlExpectation& expected = record->expected;
  HarqEntity& entity = *expected.entity;
  if (record->life != entity.life()) {
    ++counters_.stale;
    close_if_done(*record);
    return result;
  }
  result.entity = &entity;
  result.slot = expected.slot;

  // A lost DL slot explains a missing answer: the UE knew nothing of the grant or of a PDSCH.
  bool explained = record->grant_lost ||
                   (expected.pusch && is_current(*record) && entity.grant_lost(expected.harq_id));
  const phy::DetState harq_state = state_of(uci.harq);
  uint32_t n_zeros = 0;  // at the end of the CSI
  while (n_zeros < uci.csi1.n_bits && !bit_of(uci, uci.csi1, uci.csi1.n_bits - 1 - n_zeros)) {
    ++n_zeros;
  }
  const auto may_be_short = [&](const AckBit& ack) {
    return ack.shorter_by != 0 && n_zeros >= ack.shorter_by;
  };
  for (const AckBit& ack : expected.acks) {
    if (ack.seq != entity.dl_seq(ack.harq_id)) {
      explained = true;
      continue;
    }
    HarqEntity::AckState state = HarqEntity::AckState::Dtx;
    if (harq_state == phy::DetState::NotProcessed) {
      state = HarqEntity::AckState::NotProcessed;
    } else if (harq_state == phy::DetState::Present) {
      const bool in_doubt = may_be_short(ack);
      state = !bit_of(uci, uci.harq, ack.bit) ? HarqEntity::AckState::Nack
              : in_doubt                      ? HarqEntity::AckState::Dtx
                                              : HarqEntity::AckState::Ack;
    }
    const HarqEntity::Step step = entity.on_ack(ack.harq_id, state, ack.proves_dci);
    count(step, false);
    result.acks.push_back({.harq_id = ack.harq_id,
                           .ok = state == HarqEntity::AckState::Ack,
                           .given_up = step.given_up,
                           .olla = step.olla});
  }

  const phy::DetState csi_state = state_of(uci.csi1);
  if (expected.csi && csi_state == phy::DetState::Present) {
    uint32_t cqi = 0;
    for (uint32_t bit = 0; bit < uci.csi1.n_bits; ++bit) {
      cqi = cqi << 1 | uint32_t{bit_of(uci, uci.csi1, bit)};
    }
    result.cqi = static_cast<uint8_t>(cqi);
    result.cqi_in_doubt = expected.sr_in_doubt ||
                          std::any_of(expected.acks.begin(), expected.acks.end(), may_be_short);
  }

  if (expected.sr) {
    const bool alone = expected.harq_bits == 0 && !expected.csi;
    switch (state_of(uci.sr)) {
      case phy::DetState::Present:
        result.sr = bit_of(uci, uci.sr, 0) ? UciResult::Sr::Positive : UciResult::Sr::Negative;
        break;
      case phy::DetState::Dtx:
        // A UE that sends nothing else has nothing to ask for; otherwise its PUCCH was not heard.
        result.sr = alone ? UciResult::Sr::Negative : UciResult::Sr::Unknown;
        break;
      case phy::DetState::NotProcessed:
        result.sr = UciResult::Sr::Unknown;
        break;
    }
  }

  // One event for the counter of 2.12, by the HARQ-ACK if there is one. SR alone is none, since Dtx
  // is a negative SR there.
  if (expected.harq_bits != 0 || expected.csi) {
    const phy::DetState state = expected.harq_bits != 0 ? harq_state : csi_state;
    if (state == phy::DetState::Present) {
      result.effect.contact = Contact::Heard;
    } else if (state == phy::DetState::Dtx && !explained) {
      result.effect.contact = Contact::Missed;
      result.effect.raise_al = expected.harq_bits != 0;
    }
  }
  close_if_done(*record);
  return result;
}

void Harq::on_error(const phy::ErrorIndication& error, SlotPoint slot) noexcept {
  if (error.code == phy::ErrorCode::PoolExhausted && error.pdu_type == phy::PduType::Pusch) {
    if (Record* record = find(error.pdu); record != nullptr) {
      record->pool_exhausted = true;
    }
  } else if (error.message == phy::MessageId::DlTti && (error.code == phy::ErrorCode::LateRequest ||
                                                        error.code == phy::ErrorCode::SlotMissed)) {
    for (std::optional<HarqEntity>& entity : entities_) {
      if (entity->rnti() != 0) {
        entity->on_dl_lost(slot);
      }
    }
  }
}

void Harq::on_stopped() noexcept {
  for (std::optional<HarqEntity>& entity : entities_) {
    if (entity->rnti() != 0) {
      entity->release_all();
    }
  }
  releases_.clear();
}

}  // namespace gstack::ran
