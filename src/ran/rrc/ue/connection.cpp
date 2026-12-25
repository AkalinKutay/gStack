// From the first message of a UE to its context: setup, AS security, capabilities.

#include <algorithm>
#include <utility>

#include "common/log/log.h"
#include "ran/rrc/codec/capability.h"
#include "ran/rrc/codec/downlink.h"
#include "ran/rrc/codec/uplink.h"
#include "ran/rrc/ue/common.h"
#include "ran/rrc/ue/keys.h"
#include "ran/rrc/ue/l2_config.h"
#include "ran/rrc/ue/rrc.h"

namespace gstack::ran::rrc {
namespace {

constexpr NgapCause kNoAnswer = radio_cause(RadioNetworkCause::FailureInRadioInterfaceProcedure);
constexpr uint8_t kWaitS = 5;  // waitTime of RRCReject: half of the default inactivity_timer

constexpr size_t kMaxSegments = 16;  // segmentNumber, 6.2.2

// What can be said of a UE whose capabilities cannot be read
constexpr UeCapabilities unknown_capabilities() {
  UeCapabilities capabilities{};
  capabilities.max_mimo_layers_dl = 1;
  return capabilities;
}

std::optional<UeCapabilities> read_nr_capabilities(std::span<const RatCapability> rats,
                                                   uint16_t band) {
  for (const RatCapability& rat : rats) {
    if (rat.rat != RatCapability::Rat::Nr) continue;
    Result<UeCapabilities> capabilities = read_capabilities(rat.container, band);
    if (capabilities) return capabilities.value();
    GSTACK_LOG(rrc, warn, "UE-NR-Capability: {}", std::string_view(capabilities.error().message));
  }
  return std::nullopt;
}

// Of a UERadioCapability from the AMF
std::optional<UeCapabilities> read_radio_capability(const Bytes& octets, uint16_t band) {
  if (octets.empty()) return std::nullopt;
  const Result<std::vector<RatCapability>> rats = decode_radio_capability(octets);
  if (!rats) {
    GSTACK_LOG(rrc, warn, "{}", std::string_view(rats.error().message));
    return std::nullopt;
  }
  return read_nr_capabilities(rats.value(), band);
}

}  // namespace

// --- Setup ------------------------------------------------------------------------------------

void Rrc::on_ul_ccch(const L2Event::UlCcchMessage& message) {
  const BufferPtr sdu = BufferPtr::adopt(message.sdu);
  if (cell_state_ != CellState::Running) {  // StopCell has ended the random access of the UE
    count("rrc_rx_dropped", "cell");
    return;
  }
  const Result<UlCcchMessage> decoded = decode_ul_ccch(sdu.bytes());
  if (!decoded) {  // the contention resolution of the UE fails, and it tries again
    count("rrc_rx_dropped", "ccch");
    return;
  }
  std::visit(
      Overloaded{
          [&](const SetupRequest& request) { on_setup_request(message.tc_rnti, request, false); },
          [&](const ReestablishmentRequest& request) {
            on_reestablishment_request(message.tc_rnti, request);
          },
          [&](const ResumeRequest& request) {
            // There is no RRC_INACTIVE; the UE falls back to a new connection
            // (5.3.13).
            on_setup_request(message.tc_rnti,
                             {.has_s_tmsi_part = false, .identity = 0, .cause = request.cause},
                             false);
          }},
      decoded.value());
}

// fallback: the answer to an RRCReestablishmentRequest, which cannot be rejected (5.3.7). The UE
// was in the cell before, so only the room for it counts.
void Rrc::on_setup_request(Rnti tc_rnti, const SetupRequest& request, bool fallback) {
  const size_t limit = std::min<size_t>(cell_.phy.max_ue, kMaxUe);
  std::optional<size_t> free;
  for (size_t index = 0; index < limit; ++index) {
    // The one whose configurations are all back first (10.3)
    if (ues_[index] || configs_out_[index] + 3U > kConfigsPerUe) continue;
    if (!free || configs_out_[index] < configs_out_[*free]) free = index;
  }
  const bool admitted = fallback ? amf_serves_ : admits(request.cause);
  if (free && admitted) return set_up(tc_rnti, *free, request);
  count("rrc_setup_rejected", admitted ? "full" : "admission");
  if (!fallback) send_ccch(tc_rnti, kNoUe, encode_reject(kWaitS).value());
}

void Rrc::set_up(Rnti tc_rnti, size_t index, const SetupRequest& request) {
  auto ue = std::make_unique<Ue>();
  ue->key = {.index = static_cast<UeIndex>(index), .generation = ++generations_[index]};
  ue->c_rnti = tc_rnti;
  ue->request = request;
  ue->l2 = make_setup_config(cell_, static_cast<uint8_t>(index), ue->epoch);
  ue->last_signalling_us = ue->last_data_us = now_us_;
  const Result<Bytes> message = encode_setup(next_transaction(*ue), cell_, ue->l2);
  if (!message) {
    GSTACK_LOG(rrc, error, "RRCSetup: {}", std::string_view(message.error().message));
    return;
  }
  ue->srbs[0] = {ports_.srb_pdcp.create({.ue = ue->key, .lcid = 1, .epoch = ue->epoch}, *this),
                 ue->epoch};

  const uint16_t place = ports_.configs.acquire();
  GSTACK_ASSERT(place != kNoUeConfig && "every UE has at most four of them");
  ports_.configs.edit(place) = ue->l2;
  ++configs_out_[index];
  config_owner_[place] = static_cast<uint8_t>(index);
  ue->active_config = place;
  L2Command command = l2_command(L2Command::Type::AddUe, ue->key);
  command.ue_config = {.config = place, .c_rnti = tc_rnti};
  write(command);
  send_ccch(tc_rnti, ue->key, message.value());

  // Until the UE has given up the contention resolution, and a second for its answer (6.6)
  ue->guard.start(uint32_t{cell_.ra_contention_resolution_ms} + 1000);
  ue->total.start(kProcedureLimitMs);
  ues_[index] = std::move(ue);
}

void Rrc::handle(Ue& ue, const SetupComplete& message) {
  if (ue.state != UeState::SetupSent || message.transaction != ue.transaction) {
    return unexpected(ue, "RRCSetupComplete");
  }
  end_guard(ue);
  ue.total.stop();
  ue.state = UeState::Connected;
  // The cell has one PLMN, the first of SIB1.
  if (message.selected_plmn != 1 || message.nas.empty() || !amf_up_) return release(ue);
  InitialUeInfo info{.ue = ue.key,
                     .nas = message.nas,
                     .cause = ue.request.cause.value_or(EstablishmentCause::MoSignalling),
                     .selected_plmn = cell_.plmn,
                     .tmsi = s_tmsi_of(ue.request, message),
                     .amf_set = std::nullopt};
  if (message.registered_amf) info.amf_set = message.registered_amf->set;
  ue.at_ngap = true;
  ports_.ngap.initial_ue(info);
}

void Rrc::handle(Ue& ue, const UlInformationTransfer& message) {
  if (!ue.at_ngap || ue.state == UeState::Releasing || message.nas.empty()) {
    return unexpected(ue, "ULInformationTransfer");
  }
  // A UE without a session may still end it with the core, or ask for a new one (hollow_out()).
  if (ue.idle_limit.running()) ue.idle_limit.start(config_.procedure_guard_ms);
  ports_.ngap.uplink_nas(ue.key, message.nas);
}

// --- AS security (6.4) ------------------------------------------------------------------------

void Rrc::set_srb_security(Ue& ue, Lcid lcid, bool cipher) {
  const BearerSecurity security = BearerSecurity::of_srb(ue.k_gnb, ue.algorithms, cipher);
  ISrbPdcp& pdcp = *ue.srbs[lcid - 1U].pdcp;
  pdcp.set_tx_security(security.config());
  pdcp.set_rx_security(security.config());
}

Rrc::Outcome Rrc::start(Ue& ue, ContextSetup& task) {
  if (ue.secured) {  // the first part is done, see context_secured()
    if (!task.request.sessions.empty()) {
      std::vector<Bytes> nas;
      if (!task.request.nas.empty()) nas.push_back(task.request.nas);
      return set_up_sessions(ue, task.request.sessions, std::move(nas),
                             [&] { return Task(std::move(task)); });
    }
    Bytes nas = std::move(task.request.nas);
    ue.procedure = Procedure{.task = std::move(task), .results = {}, .released = {}, .change = {}};
    end_procedure(ue);
    if (!nas.empty()) ue.tasks.emplace_front(NasTransfer{std::move(nas)});
    return Outcome::Done;
  }
  ue.security_capabilities = task.request.security;
  if (task.request.ue_ambr) ue.ue_ambr = task.request.ue_ambr;
  const std::optional<SecurityAlgorithms> algorithms =
      choose_algorithms(config_, task.request.security);
  ue.k_gnb = task.k_gnb;
  task.k_gnb = {};
  ue.procedure = Procedure{.task = std::move(task), .results = {}, .released = {}, .change = {}};
  if (!algorithms) {
    give_up(ue, radio_cause(RadioNetworkCause::AlgorithmsNotSupported));
    return Outcome::Done;
  }
  ue.algorithms = *algorithms;
  // The command is protected but not ciphered, and so is the answer (5.3.4.3).
  set_srb_security(ue, 1, false);
  if (!send(ue, 1, encode_security_mode_command(next_transaction(ue), ue.algorithms))) {
    give_up(ue, radio_cause(RadioNetworkCause::RadioResourcesNotAvailable));
    return Outcome::Done;
  }
  ue.srbs[0].pdcp->set_tx_security(BearerSecurity::of_srb(ue.k_gnb, ue.algorithms, true).config());
  ue.state = UeState::SecurityPending;
  start_guard(ue);
  return Outcome::Started;
}

void Rrc::handle(Ue& ue, const SecurityModeComplete& message) {
  if (ue.given_up || !is_securing(ue) || message.transaction != ue.transaction) {
    return unexpected(ue, "SecurityModeComplete");
  }
  end_guard(ue);
  ue.srbs[0].pdcp->set_rx_security(BearerSecurity::of_srb(ue.k_gnb, ue.algorithms, true).config());
  if (ue.state == UeState::Releasing) return finish_release(ue);
  ue.secured = true;
  const Bytes& known = std::get<ContextSetup>(ue.procedure->task).request.radio_capability;
  ue.capabilities = read_radio_capability(known, cell_.band);
  if (ue.capabilities) return context_secured(ue);
  if (!send(ue, 1, encode_capability_enquiry(next_transaction(ue), cell_.band))) {
    return give_up(ue, radio_cause(RadioNetworkCause::RadioResourcesNotAvailable));
  }
  ue.state = UeState::CapabilityPending;
  start_guard(ue);
}

void Rrc::handle(Ue& ue, const SecurityModeFailure& message) {
  if (ue.given_up || !is_securing(ue) || message.transaction != ue.transaction) {
    return unexpected(ue, "SecurityModeFailure");
  }
  security_failed(ue);
}

// 5.3.1.1: the connection should be released. The UE has gone back to no protection.
void Rrc::security_failed(Ue& ue) {
  ue.srbs[0].pdcp->set_tx_security(SecurityConfig{});
  ue.srbs[0].pdcp->set_rx_security(SecurityConfig{});
  if (ue.state == UeState::Releasing) return finish_release(ue);
  ue.state = UeState::Connected;
  give_up(ue, kNoAnswer);
}

// --- Capabilities (6.4, 6.8.4) ----------------------------------------------------------------

void Rrc::handle(Ue& ue, const CapabilityInformation& message) {
  if (ue.given_up || ue.state != UeState::CapabilityPending ||
      message.transaction != ue.transaction) {
    return unexpected(ue, "UECapabilityInformation");
  }
  end_guard(ue);
  ue.segments = {};
  ue.capabilities = read_nr_capabilities(message.rats, cell_.band).value_or(unknown_capabilities());
  if (!message.rats.empty()) {
    const Result<Bytes> container = encode_radio_capability(message.rats);
    if (container) ports_.ngap.radio_capability(ue.key, container.value());
  }
  context_secured(ue);
}

// SRB1 and SRB2 keep the order, so a part that is out of order belongs to nothing.
void Rrc::handle(Ue& ue, UlMessageSegment& message) {
  if (ue.given_up || ue.state != UeState::CapabilityPending || message.number >= kMaxSegments ||
      (message.number != 0 && message.number != ue.next_segment)) {
    return unexpected(ue, "ULDedicatedMessageSegment");
  }
  if (message.number == 0) ue.segments.clear();
  ue.segments.insert(ue.segments.end(), message.container.begin(), message.container.end());
  ue.next_segment = static_cast<uint8_t>(message.number + 1);
  if (!message.last) return start_guard(ue);
  const Bytes joined = std::exchange(ue.segments, {});
  ue.next_segment = 0;
  const Result<UlDcchMessage> whole = decode_ul_dcch(joined);
  const auto* const information =
      whole ? std::get_if<CapabilityInformation>(&whole.value()) : nullptr;
  if (information == nullptr) return unexpected(ue, "a message in segments");
  handle(ue, *information);
}

// The rest of the context setup waits for its turn like any other request.
void Rrc::context_secured(Ue& ue) {
  ue.state = UeState::Secured;
  ue.tasks.push_front(std::move(ue.procedure->task));
  ue.procedure.reset();
  check_capabilities(ue);
}

// Answers in the order of the requests. Capabilities are asked for after AS security only, so a
// request that comes before it waits (TS 33.501 V17.16.0 6.5.3).
void Rrc::check_capabilities(Ue& ue) {
  while (!ue.capability_checks.empty()) {
    const Bytes& given = ue.capability_checks.front().radio_capability;
    if (given.empty() && !ue.capabilities) return;
    const std::optional<UeCapabilities> capabilities =
        given.empty() ? ue.capabilities : read_radio_capability(given, cell_.band);
    ue.capability_checks.pop_front();
    ports_.ngap.capability_check_result(
        ue.key, capabilities && capabilities->voice_over_nr && capabilities->rohc_rtp);
  }
}

}  // namespace gstack::ran::rrc
