#include "ran/ngap/proc/ngap.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>

#include <algorithm>
#include <type_traits>
#include <variant>

#include "common/log/log.h"
#include "common/sctp/sctp.h"
#include "ran/ngap/codec/wipe.h"

namespace gstack::ran::ngap {
namespace {

constexpr uint64_t kSecondUs = 1'000'000;
// Attempts to connect: after 1, 2, 4 ... 30 s (ran-protocols.md 7.1)
constexpr uint64_t kFirstIntervalS = 1, kLastIntervalS = 30;

constexpr NgapCause kUnknownPlmn{NgapCause::Group::Misc, 4};
constexpr Overload kNoOverload{false, 0xFF, 0};

template <class T, class... Types>
constexpr bool kIsOneOf = (std::is_same_v<T, Types> || ...);
template <class T>
constexpr bool kOfUe = kIsOneOf<T, DownlinkNasTransport, InitialContextSetupRequest,
                                UeContextReleaseCommand, UeContextModificationRequest,
                                PduSessionResourceSetupRequest, PduSessionResourceReleaseCommand,
                                PduSessionResourceModifyRequest, UeRadioCapabilityCheckRequest>;
// Nothing in the state of the gNB can make the request impossible.
template <class T>
constexpr bool kAlwaysAllowed =
    kIsOneOf<T, NgSetupResponse, NgSetupFailure, NgResetAcknowledge, ErrorIndication>;

std::string text(const IpAddress& address) {
  std::array<char, INET6_ADDRSTRLEN> out{};
  const int family = address.len == 4 ? AF_INET : AF_INET6;
  const char* const end = inet_ntop(family, address.bytes.data(), out.data(), out.size());
  GSTACK_ASSERT(end != nullptr);
  return end;
}

bool same(const Plmn& a, const Plmn& b) noexcept {
  return a.mcc == b.mcc && a.mnc == b.mnc && a.mnc_digits == b.mnc_digits;
}
bool same(const Guami& a, const Guami& b) noexcept {
  return same(a.plmn, b.plmn) && a.region == b.region && a.set == b.set && a.pointer == b.pointer;
}
bool same(const NgapCause& a, const NgapCause& b) noexcept {
  return a.group == b.group && a.value == b.value;
}

// 8.7.4.2.1: by one of the identifiers or by both.
bool names(const LogicalConnection& connection, const UeContext& ue) noexcept {
  if (connection.ran && *connection.ran != ue.ran) return false;
  if (connection.amf && ue.amf) return *connection.amf == *ue.amf;
  return connection.ran.has_value();
}

NgSetupRequest setup_request(const CellConfig& cell, const NgapConfig& config) {
  const PlmnSlices support{cell.plmn, {cell.slices.begin(), cell.slices.end()}};
  return {cell.plmn,
          config.gnb_id,
          config.gnb_id_bits,
          config.ran_node_name,
          {{cell.tac, {support}}},
          cell.default_paging_cycle_frames};
}

// An answer may have waited while the AMF gave the UE another identifier (8.3.4.2), and an ERROR
// INDICATION has both, whichever of them the faulty message had (8.7.5.2).
void set_ids(UplinkMessage& message, const UeContext& ue) {
  std::visit(
      [&](auto& one) {
        if constexpr (requires { one.ue; }) {
          one.ue = ue.ids();
        } else if constexpr (std::is_same_v<std::remove_cvref_t<decltype(one)>, ErrorIndication>) {
          one.amf = ue.amf;
          one.ran = ue.ran;
        }
      },
      message);
}

void log_faults(const Received& received) {
  const int procedure = received.header ? static_cast<int>(received.header->procedure) : -1;
  const int type = received.header ? static_cast<int>(received.header->type) : -1;
  if (!received.ignored.empty()) {
    GSTACK_LOG(ngap, info, "procedure={} type={} ignored_ies={} first_ie={}", procedure, type,
               received.ignored.size(), received.ignored.front().id);
  }
  if (!received.message) {
    GSTACK_LOG(ngap, warn, "procedure={} type={} not executed, reply={}", procedure, type,
               received.reply.has_value());
  }
}

}  // namespace

// --- Association ------------------------------------------------------------------------------

Ngap::Ngap(const CellConfig& cell, const NgapConfig& config, std::function<void(int fd)> watch)
    : local_address_(text(config.local_address)),
      amf_address_(text(config.amf_address)),
      amf_port_(config.amf_port),
      watch_(std::move(watch)),
      setup_(setup_request(cell, config)),
      nr_cell_identity_(cell.nr_cell_identity),
      tac_(cell.tac),
      interval_s_(kFirstIntervalS) {
  timer_.start(0);
}

void Ngap::connect() {
  auto transport = sctp_connect(local_address_, amf_address_, amf_port_);
  if (!transport) {
    GSTACK_LOG(ngap, error, "no association: {}", std::string_view(transport.error().message));
    retry_later(0);
    return;
  }
  // Only here, outside of every callback of the old one.
  transport_ = std::move(transport).value();
  transport_->set_handler(this);
  state_ = State::Connecting;
  watch_(transport_->fd());
}

void Ngap::retry_later(uint64_t wait_s) {
  state_ = State::Down;
  timer_.start(std::max(interval_s_, wait_s) * kSecondUs);
  interval_s_ = std::min(2 * interval_s_, kLastIntervalS);
}

void Ngap::lose(uint64_t wait_s) {
  if (state_ == State::Down) return;
  transport_->close();
  if (state_ == State::Ready) end_connections();
  retry_later(wait_s);
}

void Ngap::end_connections() {
  for (std::optional<UeContext>& ue : ues_) {
    if (ue) ue->connected = false;
  }
  resets_.clear();
  tell(kNoUe, AmfLost{.release_all = true});
}

void Ngap::on_connected(uint16_t streams) {
  if (state_ == State::Ready) {
    GSTACK_LOG(ngap, warn, "the AMF has restarted the association");
    end_connections();
  }
  state_ = State::Setup;
  streams_ = streams;
  if (streams < 2) {  // one for signalling without a UE, one for the UEs (TS 38.412 V17.1.0 7)
    GSTACK_LOG(ngap, error, "association with {} streams, 2 are needed", streams);
    lose();
  } else {
    GSTACK_LOG(ngap, info, "association with {} streams", streams);
    timer_.start(kAnswerLimitUs);
    send(0, setup_);
  }
  flush();
}

void Ngap::on_closed() {
  GSTACK_LOG(ngap, warn, "association lost, state={}", state_);
  lose();
  flush();
}

void Ngap::on_message(uint16_t /*stream*/, uint32_t ppid, std::span<const uint8_t> pdu) {
  if (ppid != kNgapPpid) {
    GSTACK_LOG(ngap, warn, "message with payload protocol {}", ppid);
    return;
  }
  Received received = decode(pdu);
  log_faults(received);
  receive(received);
  if (received.message) wipe_k_gnb(*received.message);
  flush();
}

bool Ngap::send(uint16_t stream, const UplinkMessage& message) {
  if (state_ != State::Setup && state_ != State::Ready) return false;
  const Result<Bytes> pdu = encode(message);
  if (pdu) return transmit(stream, message, pdu.value());
  GSTACK_LOG(ngap, error, "message {} not encoded: {}", message.index(),
             std::string_view(pdu.error().message));
  lose();
  return false;
}

void Ngap::send(UeContext& ue, UplinkMessage message) {
  if (!ue.connected) return;
  set_ids(message, ue);
  const Result<Bytes> pdu = encode(message);
  if (pdu) {
    transmit(stream_of(ue.ran), message, pdu.value());
    return;
  }
  GSTACK_LOG(ngap, error, "ran_ue_id={} message {} not encoded: {}", ue.ran, message.index(),
             std::string_view(pdu.error().message));
  abandon(ue, cause_of(RadioNetworkCause::ReleaseDueToNgranReason));
}

bool Ngap::transmit(uint16_t stream, const UplinkMessage& message, const Bytes& pdu) {
  if (transport_->send(stream, kNgapPpid, pdu)) return true;
  // The AMF and the gNB would disagree about the message from now on; NG Setup brings them
  // together again (ran-protocols.md 7.1).
  GSTACK_LOG(ngap, error, "message {} of {} bytes not accepted by SCTP", message.index(),
             pdu.size());
  lose();
  return false;
}

uint16_t Ngap::stream_of(RanUeId ran) const noexcept {
  return static_cast<uint16_t>(1 + ran % (streams_ - 1U));
}

// --- Events of ran-cp -------------------------------------------------------------------------

void Ngap::on_readable() {
  flush();
  if (transport_) transport_->on_readable();
}

void Ngap::tick(uint64_t now_us) {
  switch (state_) {
    case State::Down:
      if (timer_.expired(now_us)) connect();
      break;
    case State::Connecting:
      break;
    case State::Setup:
      if (timer_.expired(now_us)) {
        GSTACK_LOG(ngap, error, "no answer to the NG SETUP REQUEST");
        lose();
      }
      break;
    case State::Ready:
      for (std::optional<UeContext>& ue : ues_) {
        if (ue && ue->connected && ue->release_answer.expired(now_us)) {
          GSTACK_LOG(ngap, warn, "ran_ue_id={} no answer to the release request", ue->ran);
          abandon(*ue, cause_of(RadioNetworkCause::ReleaseDueToNgranReason));
        }
      }
      break;
  }
  flush();
}

void Ngap::flush() {
  while (!to_rrc_.empty()) {
    NgapToRrc& message = to_rrc_.front();  // stays where it is if RRC adds others
    // RRC may have released the UE since.
    if (message.ue == kNoUe || find(message.ue) != nullptr) rrc_->on_ngap(message);
    wipe_k_gnb(message.msg);
    to_rrc_.pop_front();
  }
}

// --- Messages of the AMF ----------------------------------------------------------------------

void Ngap::receive(Received& received) {
  const bool error_indication =
      received.header && received.header->procedure == Procedure::ErrorIndication;
  const Addressee to = error_indication ? Addressee{} : identify(received);
  if (to.error) return on_ap_id_error(received, *to.error);

  if (to.ue != nullptr && !to.ue->connected) return;  // lost when the early NAS messages were sent
  // False: with it the association or the connection of the UE has ended.
  const auto reply = [&](UplinkMessage message) {
    if (to.ue == nullptr) {
      const bool about_ue = received.amf_ue_id || received.ran_ue_id;
      return send(about_ue ? stream_of(received.ran_ue_id.value_or(0)) : uint16_t{0}, message);
    }
    answer_in_turn(*to.ue, received.header->procedure, std::move(message));
    return to.ue->connected;
  };
  if (received.reply && !reply(std::move(*received.reply))) return;
  if (received.message) {
    std::visit(
        [&](auto& message) {
          const Refusal cause = dispatch(to.ue, message);
          if (!cause) return;
          GSTACK_LOG(ngap, warn, "procedure={} refused, cause={}/{}", received.header->procedure,
                     cause->group, cause->value);
          reply(refuse(message, *cause, *received.header));
        },
        *received.message);
  } else if (received.header && received.header->type != TriggeringMessage::Initiating &&
             received.header->procedure == Procedure::NgSetup) {
    handle(NgSetupFailure{cause_of(ProtocolCause::Unspecified), 0, {}});
  }
}

template <class Message>
Ngap::Refusal Ngap::dispatch(UeContext* ue, Message& message) {
  if constexpr (kOfUe<Message>) {
    GSTACK_ASSERT(ue != nullptr && "decode() has the identifiers of a message about a UE");
    return handle(*ue, message);
  } else if constexpr (kAlwaysAllowed<Message>) {
    handle(message);
    return std::nullopt;
  } else {
    // NG Setup comes before every other procedure (8.7.1.1).
    return state_ == State::Ready ? handle(message) : kIncompatible;
  }
}

// 10.4: the message of the procedure that reports a failure, otherwise an ERROR INDICATION.
template <class Message>
UplinkMessage Ngap::refuse(const Message& message, NgapCause cause,
                           const Received::Header& header) {
  if constexpr (std::is_same_v<Message, AmfConfigurationUpdate>) {
    return AmfConfigurationUpdateFailure{cause, message.findings};
  } else if constexpr (std::is_same_v<Message, UeContextModificationRequest>) {
    return UeContextModificationFailure{message.ue, cause, message.findings};
  } else if constexpr (kIsOneOf<Message, InitialContextSetupRequest, PduSessionResourceSetupRequest,
                                PduSessionResourceModifyRequest>) {
    std::vector<SessionResult> results;
    for (const auto& session : message.request.sessions) {
      results.push_back(failed_session(session.id, cause));
    }
    if constexpr (std::is_same_v<Message, InitialContextSetupRequest>) {
      return InitialContextSetupFailure{message.ue, cause, std::move(results), message.findings};
    } else if constexpr (std::is_same_v<Message, PduSessionResourceSetupRequest>) {
      return PduSessionResourceSetupResponse{message.ue, std::move(results), std::nullopt,
                                             message.findings};
    } else {
      return PduSessionResourceModifyResponse{message.ue, std::move(results), std::nullopt,
                                              message.findings};
    }
  } else {  // send() names the UE
    return ErrorIndication{
        {}, {}, cause, CriticalityDiagnostics{header.procedure, header.type, std::nullopt, {}}};
  }
}

Ngap::Addressee Ngap::identify(const Received& received) {
  const auto has_amf_id = [&](const UeContext& ue) { return ue.amf == received.amf_ue_id; };
  if (!received.ran_ue_id) {
    if (!received.amf_ue_id) return {};
    UeContext* const ue = find_connected(has_amf_id);
    // Only the UE CONTEXT RELEASE COMMAND may do without the RAN UE NGAP ID.
    if (ue == nullptr && received.message) return {nullptr, kInconsistentRemoteUeNgapId};
    return {ue, std::nullopt};
  }
  UeContext* const ue =
      find_connected([&](const UeContext& other) { return other.ran == *received.ran_ue_id; });
  if (ue == nullptr) return {nullptr, kUnknownLocalUeNgapId};
  if (!received.amf_ue_id) return {ue, std::nullopt};
  if (!ue->amf && find_connected(has_amf_id) == nullptr) {
    // The first message from the AMF makes the connection (8.6.2.2).
    ue->amf = received.amf_ue_id;
    const std::vector<Bytes> waiting = std::exchange(ue->early_nas, {});
    for (const Bytes& nas : waiting) {
      send(*ue, UplinkNasTransport{ue->ids(), nas, location(*ue)});
    }
  }
  if (!has_amf_id(*ue)) return {nullptr, kInconsistentRemoteUeNgapId};
  return {ue, std::nullopt};
}

void Ngap::on_ap_id_error(const Received& received, NgapCause cause) {
  GSTACK_LOG(ngap, warn, "AP ID error {}, amf_ue_id={} ran_ue_id={}", cause.value,
             received.amf_ue_id.value_or(0), received.ran_ue_id.value_or(0));
  // The AMF does the same when it gets the ERROR INDICATION.
  UeContext* const ue = find_connected([&](const UeContext& other) {
    return received.amf_ue_id && other.amf == received.amf_ue_id;
  });
  if (ue != nullptr) release_locally(*ue, cause);
  send(stream_of(received.ran_ue_id.value_or(0)),
       ErrorIndication{received.amf_ue_id, received.ran_ue_id, cause, std::nullopt});
}

void Ngap::handle(const ErrorIndication& message) {
  const NgapCause cause = message.cause.value_or(cause_of(RadioNetworkCause::Unspecified));
  int procedure = -1;
  if (message.diagnostics && message.diagnostics->procedure) {
    procedure = static_cast<int>(*message.diagnostics->procedure);
  }
  GSTACK_LOG(ngap, warn, "ERROR INDICATION cause={}/{} procedure={} amf_ue_id={} ran_ue_id={}",
             cause.group, cause.value, procedure, message.amf.value_or(0), message.ran.value_or(0));
  const bool unknown_local = same(cause, kUnknownLocalUeNgapId);
  if (!unknown_local && !same(cause, kInconsistentRemoteUeNgapId)) return;
  // 10.6: the AMF has given up the connection that has the erroneous identifier; the other one may
  // be that of a UE whose connection is sound. The cause is what the AMF sees (9.3.1.2): its local
  // identifier is the AMF UE NGAP ID, the remote one the RAN UE NGAP ID.
  UeContext* const ue = find_connected([&](const UeContext& other) {
    return unknown_local ? message.amf && other.amf == message.amf : message.ran == other.ran;
  });
  if (ue != nullptr) return release_locally(*ue, cause);
  GSTACK_LOG(ngap, warn, "ERROR INDICATION: no UE has the erroneous identifier");
}

// --- NG Setup and configuration ---------------------------------------------------------------

bool Ngap::serves_cell(const std::vector<PlmnSlices>& plmns) const {
  return std::any_of(plmns.begin(), plmns.end(),
                     [&](const PlmnSlices& support) { return same(support.plmn, setup_.plmn); });
}

void Ngap::tell_availability() {
  if (guamis_.empty()) return tell(kNoUe, AmfLost{.release_all = false});
  const auto own = std::find_if(guamis_.begin(), guamis_.end(),
                                [&](const Guami& guami) { return same(guami.plmn, setup_.plmn); });
  const auto support = std::find_if(plmns_.begin(), plmns_.end(), [&](const PlmnSlices& plmn) {
    return same(plmn.plmn, setup_.plmn);
  });
  GSTACK_ASSERT(support != plmns_.end() && "serves_cell() has seen it");
  tell(kNoUe, AmfAvailable{own != guamis_.end() ? *own : guamis_.front(), support->slices});
}

void Ngap::handle(const NgSetupResponse& message) {
  if (state_ != State::Setup) {
    GSTACK_LOG(ngap, warn, "NG SETUP RESPONSE without a request");
    return;
  }
  if (!serves_cell(message.plmns)) {  // the AMF should have refused the setup (8.7.1.4)
    GSTACK_LOG(ngap, error, "the AMF does not support the PLMN of the cell");
    lose();
    return;
  }
  GSTACK_LOG(ngap, info, "NG Setup done, amf={} reported_ies={}",
             std::string_view(message.amf_name), message.reported.size());
  state_ = State::Ready;
  timer_.stop();
  interval_s_ = kFirstIntervalS;
  guamis_ = message.guamis;
  plmns_ = message.plmns;
  if (std::exchange(overloaded_, false)) tell(kNoUe, kNoOverload);  // 8.7.1.1
  tell_availability();
}

void Ngap::handle(const NgSetupFailure& message) {
  GSTACK_LOG(ngap, error, "NG SETUP FAILURE cause={}/{} time_to_wait_s={}", message.cause.group,
             message.cause.value, message.time_to_wait_s);
  if (state_ == State::Setup) lose(message.time_to_wait_s);
}

Ngap::Refusal Ngap::handle(const AmfConfigurationUpdate& message) {
  if (message.plmns && !serves_cell(*message.plmns)) return kUnknownPlmn;
  if (!send(0, AmfConfigurationUpdateAcknowledge{message.findings})) return std::nullopt;
  if (message.guamis) guamis_ = *message.guamis;
  if (message.plmns) plmns_ = *message.plmns;
  tell_availability();
  return std::nullopt;
}

Ngap::Refusal Ngap::handle(const AmfStatusIndication& message) {
  const auto changed = std::erase_if(guamis_, [&](const Guami& guami) {
    return std::any_of(message.unavailable.begin(), message.unavailable.end(),
                       [&](const Guami& other) { return same(guami, other); });
  });
  if (changed != 0) tell_availability();
  return std::nullopt;
}

Ngap::Refusal Ngap::handle(const OverloadStart& message) {
  overloaded_ = true;
  tell(kNoUe, message.overload);
  return std::nullopt;
}

Ngap::Refusal Ngap::handle(const OverloadStop& /*message*/) {
  overloaded_ = false;
  tell(kNoUe, kNoOverload);
  return std::nullopt;
}

Ngap::Refusal Ngap::handle(const Paging& message) {
  const auto is_here = [&](const Tai& area) {
    return area.tac == tac_ && same(area.plmn, setup_.plmn);
  };
  if (message.areas.empty() || std::any_of(message.areas.begin(), message.areas.end(), is_here)) {
    tell(kNoUe, message.request);
  }
  return std::nullopt;
}

// --- NG Reset ---------------------------------------------------------------------------------

Ngap::Refusal Ngap::handle(const NgReset& message) {
  ResetUes order{message.connections.empty(), {}, message.cause};
  Reset reset{{}, {message.connections, message.findings}};
  for (std::optional<UeContext>& ue : ues_) {
    const auto is_named = [&](const LogicalConnection& connection) {
      return names(connection, *ue);
    };
    if (!ue || (!order.all &&
                std::none_of(message.connections.begin(), message.connections.end(), is_named))) {
      continue;
    }
    reset.ues.push_back(ue->ran);
    if (std::exchange(ue->connected, false) && !order.all) order.ues.push_back(ue->key);
  }
  GSTACK_LOG(ngap, warn, "NG RESET cause={}/{} all={} connections={} known={}", message.cause.group,
             message.cause.value, order.all, message.connections.size(), reset.ues.size());
  tell(kNoUe, std::move(order));
  // The acknowledgement tells the 5GC that the tunnels are free again, too (8.7.4.2.1). RRC gives
  // them up with the UE.
  if (reset.ues.empty() && resets_.empty()) {
    send(0, std::move(reset.answer));
  } else {
    resets_.push_back(std::move(reset));
  }
  return std::nullopt;
}

void Ngap::handle(const NgResetAcknowledge& message) {
  // The gNB has forgotten the connections before it sent the NG RESET.
  GSTACK_LOG(ngap, info, "NG RESET ACKNOWLEDGE connections={}", message.connections.size());
}

}  // namespace gstack::ran::ngap
