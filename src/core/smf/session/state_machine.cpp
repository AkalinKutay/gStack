#include "core/smf/session/state_machine.h"

#include <algorithm>
#include <iterator>

namespace gstack::core::smf {
namespace {

template <class Event, class Transition, size_t States>
struct Row {
  Event event;
  Transition cells[States];
};
template <class Event, class Transition, size_t States, size_t Events>
constexpr bool is_complete(const Row<Event, Transition, States> (&table)[Events]) {
  for (size_t i = 0; i < Events; ++i) {
    if (static_cast<size_t>(table[i].event) != i ||
        std::any_of(std::begin(table[i].cells), std::end(table[i].cells), [](const auto& cell) {
          return cell.action == decltype(cell.action)::undefined;
        })) {
      return false;
    }
  }
  return true;
}

namespace session {

using enum SmEvent;
using enum SmAction;
constexpr SmState I = SmState::inactive;
constexpr SmState E = SmState::establishing;
constexpr SmState A = SmState::active;
constexpr SmState M = SmState::modification_pending;
constexpr SmState R = SmState::inactive_pending;

// clang-format off
constexpr Row<SmEvent, SmTransition, kSmStates> kTable[] = {
    // Without a request type the AMF hands it to the session that has the identity. 7.4 leaves the
    // reaction open; the REJECT ends the attempt before five repetitions of T3580.
    {establishment_request,
     {{ignore, I}, {refuse_establishment, E}, {refuse_establishment, A},
      {refuse_establishment, M}, {refuse_establishment, R}}},
    // 6.4.2.6 b, 6.3.2.5 d, 6.3.3.5 b
    {modification_request,
     {{refuse_unknown_session, I}, {refuse_modification, E}, {refuse_modification, A},
      {ignore, M}, {ignore, R}}},
    // 6.4.3.6 a, 6.4.3.3, 6.3.2.5 c, 6.3.3.5 c
    {release_request,
     {{refuse_unknown_session, I}, {start_release, R}, {start_release, R},
      {start_release, R}, {ignore, R}}},
    // 6.3.3.3
    {release_complete,
     {{ignore, I}, {ignore, E}, {ignore, A}, {ignore, M}, {note_ue_answer, R}}},
    // 6.3.2.3
    {modification_complete,
     {{ignore, I}, {ignore, E}, {ignore, A}, {note_ue_answer, M}, {ignore, R}}},
    // 6.3.2.4
    {modification_command_reject,
     {{ignore, I}, {ignore, E}, {ignore, A}, {cancel_modification, A}, {ignore, R}}},
    {deferred_command_answered,
     {{ignore, I}, {ignore, E}, {settle_deferred_command, A},
      {settle_deferred_command, M}, {ignore, R}}},
    // 7.3.1 a; without a session 7.3.2 d
    {unmatched_answer,
     {{ignore, I}, {report_pti_mismatch, E}, {report_pti_mismatch, A},
      {report_pti_mismatch, M}, {report_pti_mismatch, R}}},
    // 6.5.3
    {session_unknown_to_ue,
     {{ignore, I}, {end_session, I}, {end_session, I}, {end_session, I}, {end_session, I}}},
    {command_refused,
     {{ignore, I}, {ignore, E}, {ignore, A}, {cancel_modification, A}, {end_session, I}}},

    {setup_response,
     {{ignore, I}, {tunnel, A}, {tunnel, A}, {tunnel, M}, {ignore, R}}},
    // 6.4.1.7 e
    {setup_failure,
     {{ignore, I}, {reject_session, I}, {tunnel, A}, {tunnel, M}, {ignore, R}}},
    {command_accepted_by_gnb,
     {{ignore, I}, {ignore, E}, {ignore, A}, {note_gnb_answer, M}, {ignore, R}}},
    // 6.3.2.5 e: the gNB did not hand the command on
    {command_refused_by_gnb,
     {{ignore, I}, {ignore, E}, {ignore, A}, {cancel_modification, A}, {ignore, R}}},
    {release_response,
     {{ignore, I}, {ignore, E}, {tunnel, A}, {tunnel, M}, {note_gnb_answer, R}}},
    {flows_released,
     {{ignore, I}, {tunnel, E}, {tunnel, A}, {tunnel, M}, {ignore, R}}},
    {resources_released,
     {{ignore, I}, {tunnel, A}, {tunnel, A}, {tunnel, M}, {ignore, R}}},

    // 6.3.3.5 d: no user plane for a session that is being released. In `establishing` the
    // connection with the ACCEPT is gone; whether it arrived, the PDU session status will show.
    {activate,
     {{ignore, I}, {tunnel, A}, {tunnel, A}, {tunnel, M}, {ignore, R}}},
    {deactivate,
     {{ignore, I}, {tunnel, A}, {tunnel, A}, {tunnel, M}, {ignore, R}}},
    // 6.4.1.7 c; TS 23.502 V17.15.0 4.3.4.2 step 1c
    {context_released,
     {{ignore, I}, {end_session, I}, {end_session, I}, {end_session, I}, {end_session, I}}},
    // The resources of a released session are free already, the UE learns the rest from the PDU
    // session status (TS 23.502 V17.15.0 4.3.4.2 step 3 and note 6).
    {paging_failed,
     {{ignore, I}, {ignore, E}, {tunnel, A}, {tunnel, M}, {end_session, I}}},
    // 6.4.1.7 e, 6.3.2.5 e; T3592 repeats the RELEASE COMMAND
    {command_undelivered,
     {{ignore, I}, {reject_session, I}, {ignore, A}, {cancel_modification, A}, {ignore, R}}},

    {downlink_data,
     {{ignore, I}, {tunnel, E}, {tunnel, A}, {tunnel, M}, {ignore, R}}},
    {error_indication,
     {{ignore, I}, {tunnel, E}, {tunnel, A}, {tunnel, M}, {ignore, R}}},

    // 6.3.2.5 a, 6.3.3.5 a
    {timer_expired,
     {{ignore, I}, {ignore, E}, {ignore, A}, {repeat_command, M}, {repeat_command, R}}},
    {timer_expired_finally,
     {{ignore, I}, {ignore, E}, {ignore, A}, {cancel_modification, A}, {end_session, I}}},

    // 6.3.2.5 g; the resources of the gNB went with the connection
    {command_lost,
     {{ignore, I}, {ignore, E}, {ignore, A}, {cancel_modification, A}, {note_gnb_answer, R}}},
    {command_deferred,
     {{ignore, I}, {ignore, E}, {ignore, A}, {defer_modification, A}, {ignore, R}}},
    // TS 23.502 V17.15.0 4.3.4.2 step 11
    {procedure_done,
     {{ignore, I}, {ignore, E}, {ignore, A}, {finish_modification, A}, {end_session, I}}},
    // SessionManager::modify() refuses it in the other states.
    {modify,
     {{ignore, I}, {ignore, E}, {start_modification, M}, {ignore, M}, {ignore, R}}},
    // 6.3.3.2
    {release,
     {{ignore, I}, {start_release, R}, {start_release, R}, {start_release, R}, {ignore, R}}},
};
// clang-format on
static_assert(std::size(kTable) == kSmEvents && is_complete(kTable));

}  // namespace session

namespace n3 {

using U = TunnelEvent;
using enum TunnelAction;
constexpr TunnelState C = TunnelState::closed;
constexpr TunnelState P = TunnelState::paging;
constexpr TunnelState O = TunnelState::opening;
constexpr TunnelState N = TunnelState::open;
constexpr TunnelState Z = TunnelState::reopening;
constexpr TunnelState W = TunnelState::refused;
constexpr TunnelAction kNone = ignore;

// clang-format off
constexpr Row<TunnelEvent, TunnelTransition, kTunnelStates> kTable[] = {
    // TS 23.502 V17.15.0 4.3.2.2.1 step 16a
    {U::setup_accepted,
     {{kNone, C}, {kNone, P}, {forward, N}, {kNone, N}, {kNone, Z}, {kNone, W}}},
    // core-network.md 7.4: the session stays
    {U::setup_unusable,
     {{kNone, C}, {kNone, P}, {refuse_setup, W}, {kNone, N}, {kNone, Z}, {kNone, W}}},
    {U::setup_failed,
     {{kNone, C}, {kNone, P}, {close, W}, {kNone, N}, {kNone, Z}, {kNone, W}}},
    // TS 23.527 V17.6.0 5.3.2.1 step 8
    {U::release_done,
     {{kNone, C}, {kNone, P}, {kNone, O}, {kNone, N}, {call_ue, P}, {kNone, W}}},
    // TS 38.413 V17.15.0 8.2.4.2
    {U::flows_released,
     {{kNone, C}, {kNone, P}, {kNone, O}, {drop_flows, N}, {kNone, Z}, {kNone, W}}},
    {U::default_flow_released,
     {{kNone, C}, {kNone, P}, {kNone, O}, {refuse_setup, C}, {kNone, Z}, {kNone, W}}},
    {U::resources_released,
     {{kNone, C}, {kNone, P}, {replace_tunnel, C}, {replace_tunnel, C}, {kNone, Z}, {kNone, W}}},
    // TS 23.502 V17.15.0 4.2.3.2 step 5
    {U::activate,
     {{offer_setup, O}, {offer_setup, O}, {offer_setup, O}, {restart_setup, O}, {offer_setup, O},
      {offer_setup, O}}},
    // TS 23.502 V17.15.0 4.2.6 step 6a
    {U::deactivate, {{close, C}, {close, C}, {close, C}, {close, C}, {close, C}, {close, W}}},
    // core-network.md 6.4: the next packet starts a new paging
    {U::paging_failed,
     {{kNone, C}, {close, C}, {kNone, O}, {kNone, N}, {close, C}, {kNone, W}}},
    // TS 23.502 V17.15.0 4.2.3.3 step 3a
    {U::downlink_data,
     {{call_ue, P}, {kNone, P}, {kNone, O}, {kNone, N}, {kNone, Z}, {kNone, W}}},
    // TS 23.527 V17.6.0 5.3.2.1 steps 4 and 5
    {U::error_indication,
     {{kNone, C}, {kNone, P}, {kNone, O}, {release_tunnel, Z}, {kNone, Z}, {kNone, W}}},
    {U::setup_sent, {{kNone, O}, {kNone, O}, {kNone, O}, {kNone, N}, {kNone, Z}, {kNone, O}}},
    {U::ue_paged, {{kNone, P}, {kNone, P}, {kNone, O}, {kNone, N}, {kNone, P}, {kNone, P}}},
    {U::wait_over,
     {{kNone, C}, {kNone, P}, {kNone, O}, {kNone, N}, {kNone, Z}, {call_for_data, C}}},
};
// clang-format on
static_assert(std::size(kTable) == kTunnelEvents && is_complete(kTable));

}  // namespace n3
}  // namespace

SmTransition transition(SmState state, SmEvent event) noexcept {
  return session::kTable[static_cast<size_t>(event)].cells[static_cast<size_t>(state)];
}
TunnelTransition transition(TunnelState state, TunnelEvent event) noexcept {
  return n3::kTable[static_cast<size_t>(event)].cells[static_cast<size_t>(state)];
}

}  // namespace gstack::core::smf
