#include "core/smf/session/uplink.h"

#include <type_traits>
#include <variant>

#include "core/nas/qos.h"
#include "core/smf/session/messages.h"

namespace gstack::core::smf {
namespace {

using nas::SmCause;

// The event of a message that starts a procedure
template <class Message>
constexpr std::optional<SmEvent> kRequest = std::nullopt;
template <>
constexpr std::optional<SmEvent> kRequest<nas::EstablishmentRequest> =
    SmEvent::establishment_request;
template <>
constexpr std::optional<SmEvent> kRequest<nas::ModificationRequest> = SmEvent::modification_request;
template <>
constexpr std::optional<SmEvent> kRequest<nas::ReleaseRequest> = SmEvent::release_request;

SmEvent classify_answer(const Session& session, nas::SmHeader header, SmEvent answer) {
  return session.procedure && session.procedure->pti == header.pti ? answer
                                                                   : SmEvent::unmatched_answer;
}

// TS 24.501 V17.18.1 6.5.3; empty: no reaction
std::optional<SmEvent> classify_status(const Session& session, const nas::SmStatus& status) {
  const bool pti_in_use = session.procedure && session.procedure->pti == status.header.pti;
  switch (status.cause) {
    case SmCause::invalid_pdu_session_identity:
      return SmEvent::session_unknown_to_ue;
    case SmCause::pti_mismatch:
      if (!pti_in_use && status.header.pti == session.establishment_pti &&
          !session.establishment_pti_reused) {
        return SmEvent::session_unknown_to_ue;  // answers the ACCEPT
      }
      [[fallthrough]];
    case SmCause::invalid_pti:
      return pti_in_use ? std::optional(SmEvent::command_refused) : std::nullopt;
    case SmCause::invalid_mandatory_information:
    case SmCause::message_type_not_implemented:
      return SmEvent::command_refused;
    default:
      return std::nullopt;
  }
}

// The REJECT of a request; empty: the type is another one
std::optional<Bytes> make_refusal(nas::SmType type, nas::SmHeader header, SmCause cause) {
  switch (type) {
    case nas::SmType::establishment_request:
      return make_establishment_reject(header, cause, std::nullopt);
    case nas::SmType::modification_request:
      return make_modification_reject(header, cause);
    case nas::SmType::release_request:
      return make_release_reject(header, cause);
    default:
      return std::nullopt;
  }
}

template <class Reader, class Item>
void note_errors(const std::optional<nas::Octets>& contents, bool& operation, bool& filter) {
  if (!contents) {
    return;
  }
  Reader reader(*contents, Direction::ul);
  Item item;
  for (nas::QosParse parsed = reader.next(item); parsed != nas::QosParse::end;
       parsed = reader.next(item)) {
    operation = operation || parsed == nas::QosParse::operation_error;
    filter = filter || parsed == nas::QosParse::filter_error;
  }
}

}  // namespace

nas::SmCause refusal_cause(const nas::ModificationRequest& request) {
  bool operation = false;
  bool filter = false;
  note_errors<nas::QosRuleReader, nas::QosRule>(request.requested_qos_rules, operation, filter);
  note_errors<nas::QosFlowReader, nas::QosFlowDescription>(request.requested_qos_flow_descriptions,
                                                           operation, filter);
  if (operation) {
    return SmCause::syntactical_error_in_qos_operation;
  }
  return filter ? SmCause::syntactical_error_in_packet_filter
                : SmCause::service_option_not_supported;
}

std::optional<SmEvent> classify(const Session& session, const nas::UplinkSm& message) {
  return std::visit(
      [&](const auto& m) -> std::optional<SmEvent> {
        using T = std::decay_t<decltype(m)>;
        if constexpr (kRequest<T>.has_value()) {
          return kRequest<T>;
        } else if constexpr (std::is_same_v<T, nas::ReleaseComplete>) {
          return classify_answer(session, m.header, SmEvent::release_complete);
        } else if constexpr (std::is_same_v<T, nas::SmStatus>) {
          return classify_status(session, m);
        } else {
          // The AMF sends its messages in order, so the oldest command is answered first.
          if (m.header.pti == 0 && !session.deferred.empty()) {
            return SmEvent::deferred_command_answered;
          }
          return classify_answer(session, m.header,
                                 std::is_same_v<T, nas::ModificationComplete>
                                     ? SmEvent::modification_complete
                                     : SmEvent::modification_command_reject);
        }
      },
      message);
}

std::optional<Bytes> answer_error(const nas::DecodeError& error) {
  const nas::NetworkReaction reaction = nas::network_reaction(error);
  const auto cause = static_cast<SmCause>(reaction.cause);
  switch (reaction.reaction) {
    case nas::Reaction::status:
      return make_status(error.header, cause);
    case nas::Reaction::reject:
      return make_refusal(static_cast<nas::SmType>(error.message_type), error.header, cause);
    case nas::Reaction::ignore:
      break;
  }
  return std::nullopt;
}

std::optional<Bytes> answer_without_session(const nas::UplinkSm& message) {
  return std::visit(
      [](const auto& m) -> std::optional<Bytes> {
        using T = std::decay_t<decltype(m)>;
        const bool refuse = kRequest<T> && transition(SmState::inactive, *kRequest<T>).action ==
                                               SmAction::refuse_unknown_session;
        return refuse ? make_refusal(T::kType, m.header, SmCause::invalid_pdu_session_identity)
                      : std::nullopt;
      },
      message);
}

}  // namespace gstack::core::smf
