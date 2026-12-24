#include <gtest/gtest.h>

#include <tuple>
#include <variant>

#include "tests/core/amf_gmm/support.h"
#include "tests/core/fakes/fake_security.h"

// Every state with every event, on a UE that registers for the first time and on one that is
// registered and gets new keys.
namespace gstack::core::amf::test {
namespace {

constexpr std::array<State, kStates> kAllStates{
    State::deregistered,  State::identification,       State::authentication,
    State::security_mode, State::voice_check,          State::accept_sent,
    State::registered,    State::configuration_update, State::deregistration};

TEST(StateTable, MainStates) {
  // TS 24.501 5.1.3.2.3; table 10.2.2 for the states of the timers
  const std::array<MmState, kStates> expected{MmState::deregistered,
                                              MmState::common_procedure_initiated,
                                              MmState::common_procedure_initiated,
                                              MmState::common_procedure_initiated,
                                              MmState::common_procedure_initiated,
                                              MmState::common_procedure_initiated,
                                              MmState::registered,
                                              MmState::registered,
                                              MmState::deregistered_initiated};
  for (size_t i = 0; i < kStates; ++i) {
    EXPECT_EQ(mm_state(kAllStates[i]), expected[i]) << i;
  }
}

TEST(StateTable, EveryPairIsDefined) {
  for (const State state : kAllStates) {
    for (size_t e = 0; e < kEvents; ++e) {
      const Transition& cell = transition(state, static_cast<Event>(e));
      EXPECT_NE(cell.action, Action::undefined);
      bool somewhere = cell.next.may_be_gone();
      for (const State next : kAllStates) {
        somewhere = somewhere || cell.next.contains(next);
      }
      EXPECT_TRUE(somewhere);
    }
  }
}

// A connection in `state`, and the UE at its other end
struct Scene {
  explicit Scene(State target, bool registered) : ue((fakes::fake_security() = {}, subscriber())) {
    network.udm.add(subscriber());
    ue.make_auts = [this](const Rand& rand, Sqn sqn) {
      return fakes::FakeAka(ue.keys).make_auts(rand, sqn);
    };
    // With `registered` the keys of the first registration are at their end, so a new 5G AKA
    // starts when it is complete.
    const bool common = target == State::identification || target == State::authentication ||
                        target == State::security_mode;
    if (registered && common) {
      constexpr uint32_t kNearTheEnd = 0xFFFFFF - 0x20;
      fakes::fake_security().first_nas_count = kNearTheEnd;
      ue.first_count = kNearTheEnd;
    }
    if (registered && !common) {
      network.attach(id, ue);
      network.release(id, ue);
      id = kSecond;
    }
    drive(target, registered);
  }

  static fakes::FakeSubscriber subscriber() { return fakes::make_subscriber(kSupi.imsi); }

  void drive(State target, bool registered) {
    using nas::MmType;
    if (target == State::voice_check) {
      network.voice.checks = true;
    }
    network.initial(id, ue.initial(registered && ue.guti ? nas::RegistrationKind::mobility_updating
                                                         : nas::RegistrationKind::initial));
    if (target == State::voice_check) {
      if (!registered) {
        const auto complete = network.run_until(id, ue, MmType::security_mode_command);
        network.uplink(id, *complete);
      }
      return;
    }
    const bool rekey =
        registered && (target == State::identification || target == State::authentication ||
                       target == State::security_mode);
    if (rekey) {
      const auto complete = network.run_until(id, ue, MmType::registration_accept);
      network.gmm.on_context_setup(id, true);
      fakes::fake_security().first_nas_count = 0;
      ue.first_count = 0;
      network.uplink(id, *complete);
    }
    switch (target) {
      case State::identification:
        ue.refuse_challenge = nas::MmCause::mac_failure;
        network.step(id, ue);
        ue.refuse_challenge.reset();
        return;
      case State::authentication:
        return;
      case State::security_mode:
        network.step(id, ue);
        return;
      case State::accept_sent:
        pending = network.run_until(id, ue, MmType::registration_accept);
        return;
      default:
        break;
    }
    network.run(id, ue);
    Connection& c = *network.gmm.find(id);
    if (target == State::configuration_update) {
      nas::ConfigurationUpdateCommand command;
      command.indication = {.acknowledgement_requested = true, .registration_requested = true};
      network.gmm.start_procedure(c, target, command, 6s);
    } else if (target == State::deregistration) {
      nas::NetworkDeregistrationRequest command;
      command.deregistration_type.re_registration_required = true;
      network.gmm.start_procedure(c, target, command, 6s);
    } else if (target == State::deregistered) {
      network.gmm.deregister(*c.ue, SmReleaseCause::ue_deregistered);
    }
  }

  // A message as the UE sends it in this state
  Bytes protect(const Bytes& message) {
    if (!ue.security) {
      return message;
    }
    return ue.security->protect(
        message, ue.secure ? SecurityHeader::integrity_ciphered : SecurityHeader::integrity);
  }

  // false: the UE cannot make the event happen in this state
  bool deliver(Event event) {
    Gmm& gmm = network.gmm;
    using nas::RegistrationKind;
    const auto uplink = [&](const auto& message) { network.uplink(id, protect(encode(message))); };
    switch (event) {
      case Event::initial_registration:
        uplink(ue.request(RegistrationKind::initial));
        return true;
      case Event::registration_update:
        uplink(ue.request(RegistrationKind::mobility_updating));
        return true;
      case Event::registration_complete:
        uplink(nas::RegistrationComplete{});
        return ue.secure;
      case Event::identity_response:
        uplink(nas::IdentityResponse{identity_of(ue.suci)});
        return true;
      case Event::authentication_response: {
        nas::AuthenticationResponse response;
        response.res_star = Key128{};
        uplink(response);
        return true;
      }
      case Event::authentication_failure: {
        nas::AuthenticationFailure failure;
        failure.cause = nas::MmCause::mac_failure;
        uplink(failure);
        return true;
      }
      case Event::security_mode_complete:
        if (network.state(id) == State::security_mode) {
          network.step(id, ue);
          return true;
        }
        uplink(nas::SecurityModeComplete{});
        return ue.secure;
      case Event::security_mode_reject:
        uplink(nas::SecurityModeReject{nas::MmCause::security_mode_rejected});
        return true;
      case Event::service_request: {
        nas::ServiceRequest request;
        request.ngksi = {ue.ngksi, false};
        if (ue.guti) {
          request.s_tmsi = ue.guti->s_tmsi;
        }
        uplink(request);
        return true;
      }
      case Event::deregistration_request: {
        nas::UeDeregistrationRequest request;
        request.ngksi = {ue.ngksi, false};
        if (ue.guti) {
          request.mobile_identity = *ue.guti;
        } else {
          request.mobile_identity = identity_of(ue.suci);
        }
        uplink(request);
        return true;
      }
      case Event::deregistration_accept:
        uplink(nas::NetworkDeregistrationAccept{});
        return true;
      case Event::configuration_update_complete:
        uplink(nas::ConfigurationUpdateComplete{});
        return ue.secure;
      case Event::ul_nas_transport: {
        const Bytes payload{0x2E, 1, 1, 0xC1};
        nas::UlNasTransport message;
        message.payload = BytesView(payload);
        message.pdu_session_id = 1;
        uplink(message);
        return ue.secure;
      }
      case Event::mm_status:
        uplink(nas::MmStatus{nas::MmCause::protocol_error});
        return ue.secure;
      case Event::undecodable:
        network.uplink(id, protect({0x7E, 0x00, 0x41}));  // no registration type
        return true;
      case Event::timer_expired:
        if (network.state(id) == State::voice_check || network.state(id) == State::deregistered ||
            network.state(id) == State::registered) {
          return false;
        }
        network.advance(7s);
        return true;
      case Event::timer_exhausted:
        if (network.state(id) == State::deregistered || network.state(id) == State::registered) {
          return false;
        }
        network.advance(31s);
        return true;
      case Event::context_ready:
      case Event::context_failed:
        gmm.on_context_setup(id, event == Event::context_ready);
        return true;
      case Event::key_updated:
      case Event::key_update_failed:
        gmm.on_key_update(id, event == Event::key_updated);
        return true;
      case Event::release_requested:
        gmm.on_release_request(id, {0, 20}, AnReleaseCause::user_inactivity);
        return true;
      case Event::connection_lost:
        gmm.on_connection_lost(id);
        return true;
      case Event::nas_not_delivered: {
        Connection& c = *gmm.find(id);
        if (c.ue == nullptr) {
          return false;  // it never gets a message of the SMF
        }
        const Bytes payload{0x2E, 1, 0, 0xCB};
        nas::DlNasTransport message;
        message.payload = BytesView(payload);
        message.pdu_session_id = 1;
        gmm.send(c, message);
        const Bytes pdu = network.n2.downlink[id.value].back();
        network.n2.downlink[id.value].pop_back();
        const bool registered = c.ue->registered && c.state != State::deregistered;
        gmm.on_nas_not_delivered(id, pdu);
        EXPECT_EQ(network.procedures.not_delivered.size(), registered ? 1U : 0U);
        return true;
      }
      case Event::voice_known:
        gmm.voice_known(*gmm.find(id));
        return true;
    }
    return false;
  }

  ConnectionId id = kFirst;
  Network network;
  TestUe ue;
  std::optional<Bytes> pending;  // the REGISTRATION COMPLETE
};

class Sweep : public testing::TestWithParam<std::tuple<size_t, size_t, bool>> {};

TEST_P(Sweep, LeadsWhereTheTableSays) {
  const State state = kAllStates[std::get<0>(GetParam())];
  const auto event = static_cast<Event>(std::get<1>(GetParam()));
  Scene scene(state, std::get<2>(GetParam()));
  Gmm& gmm = scene.network.gmm;
  ASSERT_NE(gmm.find(scene.id), nullptr);
  ASSERT_EQ(scene.network.state(scene.id), state);
  if (!scene.deliver(event)) {
    // Nobody can make it happen: the message was discarded, or no timer runs.
    EXPECT_EQ(scene.network.state(scene.id), state);
    return;
  }

  const Next next = transition(state, event).next;
  const Connection* c = gmm.find(scene.id);
  if (c == nullptr) {
    EXPECT_TRUE(next.may_be_gone());
    EXPECT_TRUE(scene.network.n2.released(scene.id) || event == Event::connection_lost);
  } else {
    EXPECT_TRUE(next.contains(c->state)) << static_cast<int>(c->state);
    // A procedure that waits for the UE has its timer, nothing else has one.
    const bool waits = c->state != State::deregistered && c->state != State::registered;
    EXPECT_EQ(scene.network.wheel.next_expiry_ns() != INT64_MAX, waits);
    EXPECT_EQ(c->state == State::authentication, scene.network.ausf.running() == 1);
  }
  // Nothing is left behind whatever happened.
  scene.network.advance(2h + 1s);
  EXPECT_LE(gmm.connection_count(), 1U);
  EXPECT_EQ(scene.network.ausf.running(), 0U);
  if (gmm.connection_count() == 0) {
    EXPECT_EQ(gmm.registered_count(), 0U);  // implicit de-registration
    EXPECT_EQ(scene.network.wheel.next_expiry_ns(), INT64_MAX);
  }
}

INSTANTIATE_TEST_SUITE_P(EveryStateAndEvent, Sweep,
                         testing::Combine(testing::Range(size_t{0}, kStates),
                                          testing::Range(size_t{0}, kEvents), testing::Bool()));

}  // namespace
}  // namespace gstack::core::amf::test
