#include "ran/rrc/ue/rrc.h"

#include <algorithm>
#include <random>
#include <utility>
#include <variant>

#include "common/crypto/secret.h"
#include "common/log/log.h"
#include "ran/rrc/codec/downlink.h"
#include "ran/rrc/codec/uplink.h"
#include "ran/rrc/ue/common.h"
#include "ran/rrc/ue/keys.h"

namespace gstack::ran::rrc {
namespace {

constexpr NgapCause kLost = radio_cause(RadioNetworkCause::RadioConnectionWithUeLost);
constexpr NgapCause kNoAnswer = radio_cause(RadioNetworkCause::FailureInRadioInterfaceProcedure);
constexpr NgapCause kNoTransport{NgapCause::Group::Transport, 0};  // resource unavailable

// What a UE may cause at once: 16 DRBs with their sessions
constexpr size_t kCommandsOfAUe = 64;

}  // namespace

Rrc::Rrc(const CellConfig& cell, const RrcConfig& config, const RrcOptions& options,
         const RrcPorts& ports)
    : cell_(cell),
      config_(config),
      options_(options),
      ports_(ports),
      teid_generations_(kMaxUe * 256) {
  for (Rnti rnti = kFirstRefreshRnti; rnti <= kLastRefreshRnti; ++rnti) {
    refresh_rntis_.push_back(rnti);
  }
  // Late packets for a session of the last run of the process must not reach a new one (7.3).
  std::random_device random;
  for (uint16_t& generation : teid_generations_) {
    generation = static_cast<uint16_t>(random() & 0xFFF);
  }
}

// --- From the other ends ----------------------------------------------------------------------

void Rrc::on_ngap(const NgapToRrc& message) {
  std::visit(Overloaded{[&](const AmfAvailable&) {
                          amf_up_ = amf_serves_ = true;
                          update_cell();
                        },
                        [&](const AmfLost& lost) {
                          amf_serves_ = false;
                          overload_ = {false, 0xFF, 0};
                          if (lost.release_all) {
                            amf_up_ = false;
                            release_all();
                          }
                          update_cell();
                        },
                        [&](const Overload& overload) {
                          overload_ = overload;
                          overload_share_ = 0;
                          update_admission();
                        },
                        [&](const PagingRequest& request) { page(request); },
                        [&](const ResetUes& reset) {
                          if (reset.all) return release_all();
                          for (const UeKey key : reset.ues) {
                            if (Ue* const ue = find(key)) release(*ue);
                          }
                        },
                        [&](const ContextReleaseCommand&) {
                          if (Ue* const ue = find(message.ue)) release(*ue);
                        },
                        [&](const CapabilityCheckRequest& request) {
                          Ue* const ue = find(message.ue);
                          if (ue == nullptr || ue->state == UeState::Releasing) return;
                          if (ue->capability_checks.size() >= kMaxTasks)
                            return give_up(*ue, kNoAnswer);
                          ue->capability_checks.push_back(request);
                          check_capabilities(*ue);
                        },
                        [&](const DownlinkNas& request) {
                          Ue* const ue = find(message.ue);
                          if (ue == nullptr) return;
                          if (request.ue_ambr) {
                            ue->ue_ambr = request.ue_ambr;
                            ue->limits_due = true;
                          }
                          if (!request.nas.empty()) return enqueue(*ue, NasTransfer{request.nas});
                          run(*ue);
                        },
                        [&](const ContextSetupRequest& request) {
                          Ue* const ue = find(message.ue);
                          if (ue == nullptr) return;
                          ContextSetup task{.request = request, .k_gnb = {}};
                          task.k_gnb = take_key(task.request.k_gnb);
                          enqueue(*ue, std::move(task));
                        },
                        [&](const ContextModificationRequest& request) {
                          Ue* const ue = find(message.ue);
                          if (ue == nullptr) return;
                          ContextChange task{.request = request, .k_gnb = std::nullopt};
                          if (task.request.k_gnb) task.k_gnb = take_key(*task.request.k_gnb);
                          enqueue(*ue, std::move(task));
                        },
                        [&](const SessionModifyRequest& request) {
                          if (Ue* const ue = find(message.ue)) enqueue(*ue, SessionChange{request});
                        },
                        [&](const auto& request) {  // sessions
                          if (Ue* const ue = find(message.ue)) enqueue(*ue, request);
                        }},
             message.msg);
}

void Rrc::on_l2(const L2Event& event) {
  using Type = L2Event::Type;
  if (event.type == Type::CellState) return on_cell_state(event.cell);
  if (event.type == Type::UlCcch) return on_ul_ccch(event.ul_ccch);
  if (event.type == Type::ConfigReleased) return on_config_released(event.config);
  Ue* const ue = find(event.ue);
  if (ue == nullptr) return;  // it is gone meanwhile
  switch (event.type) {
    case Type::RadioLinkFailure:
      // From before the re-establishment, which has ended it, or before StopCell (6.6)
      if (cell_state_ == CellState::Stopping || newer_epoch(ue->srbs[0].epoch, event.rlf.epoch)) {
        break;
      }
      on_link_failure(*ue, event.rlf.cause);
      break;
    case Type::RadioLinkRecovered:
      // Not after StopCell: every UE has to ask for its connection again.
      if (cell_state_ != CellState::Stopping) on_link_recovered(*ue);
      break;
    case Type::UlResourcesLost:
      ue->ul_lost = true;
      run(*ue);
      break;
    case Type::SrbDelivered:
      on_delivered(*ue, event.srb_delivered);
      break;
    case Type::GbrNotFulfilled:
    case Type::GbrFulfilled:
      on_gbr_report(*ue, static_cast<DrbId>(event.lcid - drb_lcid(0)), GbrSource::RanSlot,
                    event.type == Type::GbrFulfilled);
      break;
    case Type::LinkRate:
      ue->rate = event.link_rate;
      break;
    case Type::TimingAlignmentLost:
      GSTACK_LOG(rrc, info, "ue={} timing alignment lost", index_of(ue->key));
      break;
    case Type::CellState:
    case Type::UlCcch:
    case Type::ConfigReleased:
    case Type::ContentionResolved:
      break;
  }
}

void Rrc::on_ul_srb(const RlcRxSdu& sdu) {
  const BearerId bearer = sdu.bearer;
  Ue* const ue = find(bearer.ue);
  if (ue == nullptr || bearer.lcid < 1 || bearer.lcid > 2 || !ue->srbs[bearer.lcid - 1U].pdcp) {
    BufferPtr::adopt(sdu.sdu);
    return;
  }
  in_pdcp_ = true;
  ue->srbs[bearer.lcid - 1U].pdcp->on_sdu(sdu);
  in_pdcp_ = false;
  if (sdu.barrier) on_barrier(*ue, bearer.lcid, bearer.epoch);
  run(*ue);
}

void Rrc::on_srb_sdu(UeKey key, Lcid lcid, const BufferView& message) {
  Ue* const ue = find(key);
  GSTACK_ASSERT(ue != nullptr && "the PDCP of a UE that is gone");
  Result<UlDcchMessage> decoded = decode_ul_dcch(message.bytes());
  if (!decoded) {
    count("rrc_rx_dropped", decoded.error().code == Errc::unsupported ? "unsupported" : "broken");
    GSTACK_LOG(rrc, warn, "ue={} UL-DCCH: {}", index_of(key),
               std::string_view(decoded.error().message));
    return;
  }
  ue->last_signalling_us = now_us_;
  UlDcchMessage& received = decoded.value();
  if (lcid == 2 && !std::holds_alternative<UlInformationTransfer>(received) &&
      !std::holds_alternative<UlMessageSegment>(received)) {
    return unexpected(*ue, "SRB2");
  }
  std::visit([&](auto& contents) { handle(*ue, contents); }, received);
}

void Rrc::on_srb_integrity_failure(UeKey key, Lcid lcid) {
  Ue* const ue = find(key);
  GSTACK_ASSERT(ue != nullptr && "the PDCP of a UE that is gone");
  GSTACK_LOG(rrc, warn, "ue={} integrity failure on SRB{}", index_of(key), lcid);
  if (is_securing(*ue) && lcid == 1 && !ue->given_up) security_failed(*ue);
}

// NAS that has crossed with the SecurityModeCommand, and the answer of a UE that does not accept it
// (5.3.4.3). Nothing else may come without protection by then, a SecurityModeComplete least of all
// (B.1). NAS has a protection of its own.
bool Rrc::on_srb_unprotected(UeKey key, Lcid lcid, const BufferView& message) {
  Ue* const ue = find(key);
  GSTACK_ASSERT(ue != nullptr && "the PDCP of a UE that is gone");
  if (lcid != 1 || !is_securing(*ue) || ue->given_up) return false;
  Result<UlDcchMessage> decoded = decode_ul_dcch(message.bytes());
  if (!decoded) return false;
  const auto* const nas = std::get_if<UlInformationTransfer>(&decoded.value());
  const auto* const failure = std::get_if<SecurityModeFailure>(&decoded.value());
  if (nas == nullptr && failure == nullptr) return false;
  count("rrc_rx_unprotected", nas != nullptr ? "nas" : "failure");
  ue->last_signalling_us = now_us_;
  if (nas != nullptr) {
    handle(*ue, *nas);
  } else {
    handle(*ue, *failure);
  }
  return true;
}

// Whatever the UE says on this SRB comes to nothing, so the connection ends.
void Rrc::on_srb_stuck(UeKey key, Lcid lcid) {
  Ue* const ue = find(key);
  GSTACK_ASSERT(ue != nullptr && "the PDCP of a UE that is gone");
  GSTACK_LOG(rrc, warn, "ue={} SRB{} waits for a message that is lost", index_of(key), lcid);
  if (is_securing(*ue) && !ue->given_up) return security_failed(*ue);
  give_up(*ue, kNoAnswer);
}

void Rrc::on_up(const UpEvent& event) {
  using Type = UpEvent::Type;
  if (event.type == Type::N3PathFailure) {
    for_each_ue([&](Ue& ue) {
      std::vector<Session> sessions = ue.bearers.sessions;  // the UE may lose them here
      if (ue.procedure && ue.procedure->change) {
        const std::vector<Session>& next = ue.procedure->change->bearers.sessions;
        sessions.insert(sessions.end(), next.begin(), next.end());
      }
      for (const Session& session : sessions) {
        const IpAddress& peer = session.ul.peer;
        if (peer.len == event.peer.len &&
            std::equal(peer.bytes.begin(), peer.bytes.begin() + peer.len,
                       event.peer.bytes.begin())) {
          drop_session(ue, session.id, kNoTransport);
        }
      }
    });
    return;
  }
  Ue* const ue = find(event.ue);
  if (ue == nullptr) return;
  switch (event.type) {
    case Type::Applied:
      on_applied(*ue, event.drb, event.epoch);
      break;
    case Type::IntegrityFailure:
      GSTACK_LOG(rrc, warn, "ue={} drb={} integrity failure", index_of(ue->key), event.drb);
      break;
    case Type::CountThreshold: {
      const Drb* const drb = ue->bearers.find_drb(event.drb);
      if (drb == nullptr) break;
      if (drb->config.pdcp.rlc_am) {  // keeps COUNT with a new key (4.5)
        if (std::find(ue->worn_drbs.begin(), ue->worn_drbs.end(), event.drb) ==
            ue->worn_drbs.end()) {
          ue->worn_drbs.push_back(event.drb);
        }
      } else {
        ue->refresh_due = true;
      }
      run(*ue);
      break;
    }
    case Type::UlPerNotFulfilled:
    case Type::UlPerFulfilled:
      on_gbr_report(*ue, event.drb, GbrSource::RanUp, event.type == Type::UlPerFulfilled);
      break;
    case Type::Activity:
      on_activity(*ue, event.activity);
      break;
    case Type::GtpErrorIndication:
      drop_session(*ue, event.session, kNoTransport);
      break;
    case Type::N3PathFailure:
      break;
  }
}

void Rrc::set_radio(bool available) {
  radio_ = available;
  update_cell();
}
void Rrc::set_admission(bool allowed) { admission_ = allowed; }

void Rrc::tick(uint64_t now_us) {
  now_us_ = now_us;
  if (cell_retry_.expired(now_us)) update_cell();
  for_each_ue([&](Ue& ue) { tick(ue); });
  send_pages();
}

void Rrc::tick(Ue& ue) {
  if (ue.release_limit.expired(now_us_)) return remove(ue);
  if (ue.state == UeState::Releasing) {
    if (ue.guard.expired(now_us_)) finish_release(ue);  // no answer to the SecurityModeCommand
    return;
  }
  if (ue.lost_limit.expired(now_us_)) return give_up(ue, kLost);
  if (ue.guard.expired(now_us_) || ue.total.expired(now_us_) || ue.refresh_limit.expired(now_us_) ||
      ue.refresh_total.expired(now_us_)) {
    return give_up(ue, kNoAnswer);
  }
  if (ue.idle_limit.expired(now_us_)) {  // no session is left
    request_release(ue, radio_cause(RadioNetworkCause::ReleaseDueToNgranReason));
  }
  // ran-up knows nothing of a UE without a session. One that has just lost its last one may have
  // had data only, and gets the time to ask for another (hollow_out()).
  if ((ue.state == UeState::Connected || ue.state == UeState::Secured) && !ue.given_up &&
      !ue.idle_limit.running() &&
      now_us_ - ue.last_signalling_us >= uint64_t{1000} * config_.inactivity_timer_ms) {
    request_release(ue, radio_cause(RadioNetworkCause::UserInactivity));
  }
  check_gbr_watches(ue);
  if (ue.reestablishment && ue.reestablishment->limit.expired(now_us_)) ue.reestablishment.reset();
  try_reestablishment(ue);
  run(ue);
}

// --- UEs --------------------------------------------------------------------------------------

Ue* Rrc::find(UeKey key) {
  const size_t index = index_of(key);
  if (index >= ues_.size() || !ues_[index] || !(ues_[index]->key == key)) return nullptr;
  return ues_[index].get();
}

std::optional<UeState> Rrc::state_of(UeKey key) const {
  const size_t index = index_of(key);
  if (index >= ues_.size() || !ues_[index] || !(ues_[index]->key == key)) return std::nullopt;
  return ues_[index]->state;
}

size_t Rrc::ue_count() const noexcept {
  return static_cast<size_t>(
      std::count_if(ues_.begin(), ues_.end(), [](const auto& ue) { return ue != nullptr; }));
}

void Rrc::unexpected(const Ue& ue, std::string_view message) {
  count("rrc_rx_unexpected", message);
  GSTACK_LOG(rrc, warn, "ue={} state={} unexpected: {}", index_of(ue.key), ue.state, message);
}

// --- Timers -----------------------------------------------------------------------------------

void Rrc::start_guard(Ue& ue) {
  ue.guard.start(config_.procedure_guard_ms);
  ue.guard_paused = ue.lost;
  if (ue.lost) ue.guard.stop();
  // Of the procedure as a whole, also if it starts again after a re-establishment
  if (!ue.total.running()) ue.total.start(kProcedureLimitMs);
}

void Rrc::end_guard(Ue& ue) {
  ue.guard.stop();
  ue.guard_paused = false;
}

void Rrc::on_link_failure(Ue& ue, L2Event::RlfCause cause) {
  if (ue.lost) return;
  GSTACK_LOG(rrc, info, "ue={} state={} radio link failure, cause={}", index_of(ue.key), ue.state,
             cause);
  ue.lost = true;
  if (ue.state == UeState::Releasing) return;
  if (!ue.given_up) {
    ue.lost_limit.start(uint32_t{cell_.timers.t310_ms} + cell_.timers.t311_ms + kSpareMs);
  }
  if (ue.guard.running()) {
    ue.guard.stop();
    ue.guard_paused = true;
  }
}

void Rrc::on_link_recovered(Ue& ue) {
  if (!std::exchange(ue.lost, false)) return;
  ue.lost_limit.stop();
  if (std::exchange(ue.guard_paused, false)) ue.guard.start(config_.procedure_guard_ms);
  run(ue);
}

// --- The end of a UE --------------------------------------------------------------------------

void Rrc::request_release(Ue& ue, NgapCause cause) {
  if (!ue.at_ngap || ue.release_requested || ue.state == UeState::Releasing) return;
  ue.release_requested = true;
  ports_.ngap.request_release(ue.key, cause, ue.bearers.session_ids());
}

void Rrc::give_up(Ue& ue, NgapCause cause) {
  if (ue.given_up || ue.state == UeState::Releasing) return;
  GSTACK_LOG(rrc, warn, "ue={} state={} given up, cause={}", index_of(ue.key), ue.state,
             cause.value);
  ue.given_up = true;
  for (Timer* timer : {&ue.guard, &ue.total, &ue.lost_limit, &ue.refresh_limit, &ue.refresh_total,
                       &ue.idle_limit}) {
    timer->stop();
  }
  ue.guard_paused = false;
  ue.reestablishment.reset();
  if (!ue.at_ngap) {  // nobody else knows it
    return in_pdcp_ ? release(ue) : remove(ue);
  }
  for (const Bytes& nas : std::exchange(ue.undelivered, {})) {
    ports_.ngap.nas_not_delivered(ue.key, nas, cause);
  }
  for (SentMessage& message : ue.sent) {
    const Bytes nas = std::exchange(message.nas, {});
    if (!nas.empty()) ports_.ngap.nas_not_delivered(ue.key, nas, cause);
  }
  if (ue.procedure) report(ue, *ue.procedure, cause);
  for (Task& task : std::exchange(ue.tasks, {})) {
    Procedure procedure{.task = std::move(task), .results = {}, .released = {}, .change = {}};
    report(ue, procedure, cause);
  }
  // A refresh that ran-slot has not carried out stays known: until then nothing may be sent (9.5).
  if (ue.procedure && !(ue.procedure->change && ue.procedure->change->key)) ue.procedure.reset();
  request_release(ue, cause);
}

void Rrc::release(Ue& ue) {
  if (ue.state == UeState::Releasing) return;
  const bool refreshing = ue.procedure && ue.procedure->change && ue.procedure->change->key &&
                          ue.srbs[0].epoch != ue.procedure->change->key->epoch;
  if (ue.lost && !in_pdcp_) return remove(ue);
  // Before the UE has taken the SecurityModeCommand it cannot read what is ciphered, and it may
  // refuse the command: the rest waits for its answer, or for the end of the guard time.
  const bool securing = ue.state == UeState::SecurityPending && ue.guard.running();
  for (Timer* timer :
       {&ue.total, &ue.lost_limit, &ue.refresh_limit, &ue.refresh_total, &ue.idle_limit}) {
    timer->stop();
  }
  ue.reestablishment.reset();
  ue.state = UeState::Releasing;
  if (securing) return;
  ue.guard.stop();
  if (refreshing) {  // until the UE has the new key it gets nothing more, see on_barrier()
    ue.release_limit.start(kReleaseMs);
    return;
  }
  finish_release(ue);
}

void Rrc::finish_release(Ue& ue) {
  if (ue.lost && !in_pdcp_) return remove(ue);
  ue.release_limit.start(kReleaseMs);
  // The last words of the core, unless the UE can take NAS neither on SRB1 any more nor on SRB2 yet
  const bool can_take_nas = (ue.dl_closed & kSrb2) == 0;
  for (const Task& task : std::exchange(ue.tasks, {})) {
    const auto* const nas = std::get_if<NasTransfer>(&task);
    if (nas != nullptr && !(can_take_nas && send_nas(ue, nas->nas))) {
      count("rrc_tx_dropped", "release");
      ports_.ngap.nas_not_delivered(ue.key, nas->nas, radio_cause(RadioNetworkCause::Unspecified));
    }
  }
  send_release(ue);
}

void Rrc::send_release(Ue& ue) {
  if (!send(ue, 1, encode_release(next_transaction(ue)), {}, true)) {
    GSTACK_LOG(rrc, warn, "ue={} goes without an RRCRelease", index_of(ue.key));
  }
}

void Rrc::release_all() {
  for_each_ue([&](Ue& ue) {
    if (ue.at_ngap) release(ue);
  });
}

void Rrc::remove(Ue& ue) {
  GSTACK_ASSERT(!in_pdcp_ && "a UE cannot go while its PDCP calls");
  const UeKey key = ue.key;
  GSTACK_LOG(rrc, info, "ue={} removed, state={}", index_of(key), ue.state);
  std::vector<Rnti> rntis = ue.retired_rntis;
  if (ue.procedure && ue.procedure->change && ue.procedure->change->key) {
    rntis.push_back(ue.procedure->change->key->c_rnti);
  }
  if (is_refresh_rnti(ue.c_rnti)) rntis.push_back(ue.c_rnti);
  std::sort(rntis.begin(), rntis.end());
  rntis.erase(std::unique(rntis.begin(), rntis.end()), rntis.end());
  if (!rntis.empty()) rntis_with_config_[ue.active_config] = std::move(rntis);

  write(l2_command(L2Command::Type::RemoveUe, key));
  if (ue.at_up) {
    UpCommand command = up_command(UpCommand::Type::RemoveUe, key);
    write(command);
  }
  const bool at_ngap = ue.at_ngap;
  const std::vector<PduSessionId> sessions = ue.bearers.session_ids();
  ues_[index_of(key)].reset();
  if (at_ngap) ports_.ngap.context_released(key, sessions);
}

// --- Commands ---------------------------------------------------------------------------------

L2Command Rrc::l2_command(L2Command::Type type, UeKey key) {
  L2Command command{};
  command.type = type;
  command.seq = ++seq_;
  command.ue = key;
  return command;
}

void Rrc::write(const L2Command& command) {
  GSTACK_ASSERT(ports_.l2_cmd.try_push(command) && "l2_cmd is full");
}

UpCommand Rrc::up_command(UpCommand::Type type, UeKey key, PduSessionId session, DrbId drb) {
  UpCommand command{};
  command.type = type;
  command.seq = ++seq_;
  command.ue = key;
  command.session = session;
  command.drb = drb;
  return command;
}

void Rrc::write(UpCommand& command) {
  GSTACK_ASSERT(ports_.up_cmd.try_push(command) && "up_cmd is full");
  crypto::secure_zero(&command, sizeof(command));
}

bool Rrc::can_configure(const Ue& ue, size_t configs) const {
  return configs_out_[index_of(ue.key)] + configs <= kConfigsPerUe &&
         ports_.l2_cmd.free_slots() >= kCommandsOfAUe &&
         ports_.up_cmd.free_slots() >= kCommandsOfAUe;
}

void Rrc::push_config(Ue& ue, const UeL2Config& config) {
  const size_t index = index_of(ue.key);
  GSTACK_ASSERT(configs_out_[index] < kConfigsPerUe && "a fifth configuration of a UE (10.3)");
  const uint16_t place = ports_.configs.acquire();
  GSTACK_ASSERT(place != kNoUeConfig && "every UE has at most four of them");
  ports_.configs.edit(place) = config;
  ++configs_out_[index];
  config_owner_[place] = static_cast<uint8_t>(index);
  L2Command command = l2_command(L2Command::Type::ReconfigureUe, ue.key);
  command.ue_config = {.config = place, .c_rnti = 0};
  write(command);
  ue.prepared_config = place;
}

void Rrc::activate_config(Ue& ue) {
  write(l2_command(L2Command::Type::ActivateConfig, ue.key));
  ue.active_config = std::exchange(ue.prepared_config, kNoUeConfig);
}

void Rrc::on_config_released(uint16_t config) {
  ports_.configs.release(config);
  const size_t index = config_owner_[config];
  --configs_out_[index];
  if (const auto gone = rntis_with_config_.extract(config)) {
    refresh_rntis_.insert(refresh_rntis_.end(), gone.mapped().begin(), gone.mapped().end());
  }
  if (Ue* const ue = ues_[index].get()) {
    try_reestablishment(*ue);
    run(*ue);
  }
}

// --- Messages to a UE -------------------------------------------------------------------------

BufferPtr Rrc::buffer_of(std::span<const uint8_t> message) {
  constexpr uint32_t kFront = 8, kBehind = 4;  // PDCP header, MAC-I
  for (BufferPool* const pool : {&ports_.packets, &ports_.large_packets}) {
    BufferPtr buffer = pool->try_acquire();
    if (!buffer || buffer.bytes().size() < kFront + message.size() + kBehind) continue;
    buffer.set_window(kFront, static_cast<uint32_t>(message.size()));
    std::copy(message.begin(), message.end(), buffer.bytes().begin());
    return buffer;
  }
  count("rrc_tx_dropped", "no_buffer");
  return {};
}

void Rrc::send_ccch(Rnti tc_rnti, UeKey key, std::span<const uint8_t> message) {
  BufferPtr sdu = buffer_of(message);
  if (!sdu) return;  // the UE tries again
  L2Command command = l2_command(L2Command::Type::CcchResponse, key);
  command.ccch = {.tc_rnti = tc_rnti, .release_rnti = key == kNoUe, .sdu = sdu.release()};
  write(command);
}

uint8_t Rrc::next_transaction(Ue& ue) {
  ue.transaction = static_cast<uint8_t>((ue.transaction + 1) % 4);
  return ue.transaction;
}

bool Rrc::send(Ue& ue, Lcid lcid, const Result<Bytes>& message, Bytes nas, bool release) {
  if (!message) {
    GSTACK_LOG(rrc, error, "ue={} message not encoded: {}", index_of(ue.key),
               std::string_view(message.error().message));
    return false;
  }
  const size_t places = release ? kMaxSent : kMaxSent - 1;
  if (message.value().size() > kMaxSrbMessage || ue.sent.size() >= places) return false;
  BufferPtr buffer = buffer_of(message.value());
  if (!buffer) return false;
  Srb& srb = ue.srbs[lcid - 1U];
  const uint32_t sn = srb.pdcp->send(std::move(buffer));
  ue.sent.push_back({.lcid = lcid,
                     .epoch = srb.epoch,
                     .sn = sn,
                     .nas = std::move(nas),
                     .release = release,
                     .large = message.value().size() > kSmallMessage});
  return true;
}

// On SRB2 as soon as there is one (6.2)
bool Rrc::send_nas(Ue& ue, const Bytes& nas) {
  const Result<Bytes> message = encode_information_transfer(next_transaction(ue), nas);
  if (message && message.value().size() > kSmallMessage &&
      std::any_of(ue.sent.begin(), ue.sent.end(),
                  [](const SentMessage& sent) { return sent.large; })) {
    return false;  // the next one when the UE has got this one
  }
  return send(ue, ue.srb2 ? 2 : 1, message, nas);
}

void Rrc::on_delivered(Ue& ue, const L2Event::SrbDelivery& delivered) {
  const auto same_srb = [&](const SentMessage& message) {
    return message.lcid == delivered.lcid && message.epoch == delivered.epoch;
  };
  const auto last = std::find_if(ue.sent.begin(), ue.sent.end(), [&](const SentMessage& message) {
    return same_srb(message) && message.sn == delivered.pdcp_sn_up_to;
  });
  if (last == ue.sent.end()) return;
  bool released = false;
  std::deque<SentMessage> rest;
  for (auto it = ue.sent.begin(); it != ue.sent.end(); ++it) {
    if (it <= last && same_srb(*it)) {
      released = released || it->release;
    } else {
      rest.push_back(std::move(*it));
    }
  }
  ue.sent = std::move(rest);
  if (released) return remove(ue);
  run(ue);
}

// A change of the key drops what the UE has not acknowledged (4.5). NAS sees a message only once,
// also if it comes twice (TS 24.501 V17.18.1 4.4.3.2).
void Rrc::requeue_undelivered(Ue& ue) {
  std::vector<Task> again;
  std::erase_if(ue.sent, [&](SentMessage& message) {
    if (message.epoch == ue.srbs[message.lcid - 1U].epoch) return false;
    if (!message.nas.empty()) again.emplace_back(NasTransfer{std::move(message.nas)});
    return true;
  });
  ue.tasks.insert(ue.tasks.begin(), std::make_move_iterator(again.begin()),
                  std::make_move_iterator(again.end()));
}

}  // namespace gstack::ran::rrc
