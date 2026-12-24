#include "core/amf/gmm/state.h"

#include <initializer_list>

namespace gstack::core::amf {
namespace {

constexpr State D = State::deregistered;
constexpr State I = State::identification;
constexpr State A = State::authentication;
constexpr State S = State::security_mode;
constexpr State V = State::voice_check;
constexpr State C = State::accept_sent;
constexpr State R = State::registered;
constexpr State U = State::configuration_update;
constexpr State X = State::deregistration;
constexpr Next kGone = Next::gone();

using States = std::initializer_list<State>;

struct Table {
  std::array<std::array<Transition, kEvents>, kStates> cells{};
  bool defined_twice = false;

  constexpr void set(States states, Event event, Action action, Next next) {
    for (const State state : states) {
      Transition& cell = cells[static_cast<size_t>(state)][static_cast<size_t>(event)];
      defined_twice = defined_twice || cell.action != Action::undefined;
      cell = {action, next};
    }
  }
  // The procedure goes on, if there is one.
  constexpr void stay(States states, Event event, Action action, Next other = {}) {
    for (const State state : states) {
      // An initial message that starts nothing ends its connection. In `registered` a new 5G AKA
      // starts when a NAS COUNT is close to its end (4.4.3.5).
      const Next more = state == D ? kGone : state == R ? Next(A) : Next();
      set({state}, event, action, Next(state) | more | other);
    }
  }
  constexpr bool complete() const {
    for (const auto& row : cells) {
      for (const Transition& cell : row) {
        if (cell.action == Action::undefined) {
          return false;
        }
      }
    }
    return true;
  }
};

constexpr Table make_table() {
  Table t;

  // Registration
  const Next progress = Next(I) | A | V | C | kGone;
  for (const Event e : {Event::initial_registration, Event::registration_update}) {
    t.set({D, R}, e, Action::start_registration, progress);
    // 5.4.2.7 c, 5.4.3.6 c to e, 5.5.1.2.8 e, 5.5.1.3.8 e
    t.set({I, A, V}, e, Action::repeat_registration, progress);
    t.set({S}, e, Action::repeat_registration, progress | S);
    t.set({C}, e, Action::registration_after_accept, progress);  // 5.5.1.2.8 d, g; 5.5.1.3.8 d
    t.set({U}, e, Action::registration_instead, progress);       // 5.4.4.6 d
  }
  t.set({X}, Event::initial_registration, Action::registration_instead, progress);  // 5.5.2.3.5 d
  // 5.5.2.3.5 e; gStack sends none of the causes #11, #12, #13 and #15.
  t.stay({X}, Event::registration_update, Action::ignore);
  t.set({C}, Event::registration_complete, Action::complete_registration, Next(R) | A | D | kGone);
  t.set({V}, Event::voice_known, Action::accept_registration, Next(C) | kGone);
  t.stay({D, I, A, S, C, R, U, X}, Event::voice_known, Action::ignore);

  // Common procedures. An answer that nobody waits for is ignored (7.4: up to the network).
  t.set({I}, Event::identity_response, Action::use_identity, Next(A) | kGone);
  t.set({A}, Event::authentication_response, Action::check_response, Next(A) | S | I | kGone);
  t.set({A}, Event::authentication_failure, Action::handle_authentication_failure,
        Next(A) | I | kGone);
  t.set({S}, Event::security_mode_complete, Action::complete_security_mode,
        Next(V) | C | R | kGone);
  t.set({S}, Event::security_mode_reject, Action::abort_registration, Next(R) | kGone);
  t.stay({D, I, A, S, V, R, U, X}, Event::registration_complete, Action::ignore);
  t.stay({D, A, S, V, C, R, U, X}, Event::identity_response, Action::ignore);
  t.stay({D, I, S, V, C, R, U, X}, Event::authentication_response, Action::ignore);
  t.stay({D, I, S, V, C, R, U, X}, Event::authentication_failure, Action::ignore);
  t.stay({D, I, A, V, C, R, U, X}, Event::security_mode_complete, Action::ignore);
  t.stay({D, I, A, V, C, R, U, X}, Event::security_mode_reject, Action::ignore);

  // Procedures of ConnectionProcedures
  t.set({I, A, S, V}, Event::service_request, Action::drop_registration_and_serve,
        Next(D) | R | A | kGone);  // 5.4.2.7 c
  t.stay({D}, Event::service_request, Action::serve, Next(R) | A);
  t.stay({C, R}, Event::service_request, Action::serve, kGone);
  t.stay({U}, Event::service_request, Action::serve, Next(R) | A | kGone);  // 5.4.4.6 e
  t.stay({X}, Event::service_request, Action::ignore);                      // 5.5.2.3.5 f
  t.set({I, A, S, V}, Event::deregistration_request, Action::drop_registration_and_serve,
        Next(D) | R | A | kGone);  // 5.4.2.7 c, 5.4.3.6 f
  t.stay({D}, Event::deregistration_request, Action::serve);
  t.stay({R}, Event::deregistration_request, Action::serve, Next(D) | kGone);
  t.stay({C}, Event::deregistration_request, Action::deregister_after_accept,
         Next(D) | R | kGone);  // 5.5.1.2.8 h, 5.5.1.3.8 g
  t.set({U}, Event::deregistration_request, Action::serve, Next(D) | R | A | kGone);  // 5.4.4.6 c
  t.stay({X}, Event::deregistration_request, Action::serve, Next(D) | kGone);         // 5.5.2.3.5 c
  t.set({X}, Event::deregistration_accept, Action::serve, Next(D) | kGone);
  t.stay({D, I, A, S, V, C, R, U}, Event::deregistration_accept, Action::ignore);
  t.set({U}, Event::configuration_update_complete, Action::serve, Next(R) | A | kGone);
  t.stay({D, I, A, S, V, C, R, X}, Event::configuration_update_complete, Action::ignore);
  t.stay({I, A, S, V, C, U}, Event::ul_nas_transport, Action::serve, kGone);
  t.stay({R}, Event::ul_nas_transport, Action::serve, Next(U) | X | kGone);
  t.stay({D, X}, Event::ul_nas_transport, Action::ignore);
  t.stay({I, A, S, V, C, R, U, X}, Event::nas_not_delivered, Action::serve, kGone);
  t.stay({D}, Event::nas_not_delivered, Action::ignore);

  // 5.4.6.3; clause 7
  t.stay({D, I, A, S, V, C, R, U, X}, Event::mm_status, Action::ignore);
  t.stay({D, I, A, S, V, C, R, U, X}, Event::undecodable, Action::report_error, kGone);

  // 5.4.1.3.7 b, 5.4.2.7 b, 5.4.3.6 b, 5.5.1.2.8 c, 5.4.4.6 a, 5.5.2.3.5 a. The timer of
  // `voice_check` has one expiry only; D and R have none.
  t.stay({I, A, S, C, U, X}, Event::timer_expired, Action::retransmit, kGone);
  t.set({I, A, S, V, C}, Event::timer_exhausted, Action::give_up, kGone);
  t.set({U}, Event::timer_exhausted, Action::procedure_failed, Next(R) | A | kGone);
  t.set({X}, Event::timer_exhausted, Action::procedure_failed, Next(D) | kGone);
  t.stay({D, V, R}, Event::timer_expired, Action::ignore);
  t.stay({D, R}, Event::timer_exhausted, Action::ignore);

  // N2
  t.set({V}, Event::context_ready, Action::start_voice_check, Next(V) | C | kGone);
  t.set({V}, Event::key_updated, Action::start_voice_check, Next(V) | C | kGone);
  t.stay({D, I, A, S, C, R, U, X}, Event::context_ready, Action::mark_context_ready);
  t.stay({D, I, A, S, C, R, U, X}, Event::key_updated, Action::mark_context_ready);
  for (const Event e :
       {Event::context_failed, Event::key_update_failed, Event::release_requested}) {
    t.set({D, I, A, S, V, C, R, U, X}, e, Action::release, kGone);  // TS 33.501 6.9.4.4
  }
  t.set({D, I, A, S, V, C, R, U, X}, Event::connection_lost, Action::lose_connection, kGone);
  return t;
}

constexpr Table kTable = make_table();
static_assert(kTable.complete(), "a pair of state and event is not defined");
static_assert(!kTable.defined_twice, "a pair of state and event is defined twice");

}  // namespace

const Transition& transition(State state, Event event) noexcept {
  return kTable.cells[static_cast<size_t>(state)][static_cast<size_t>(event)];
}

}  // namespace gstack::core::amf
