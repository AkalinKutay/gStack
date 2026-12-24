#include <algorithm>

#include "tests/core/amf_gmm/support.h"
#include "tests/core/fakes/fake_security.h"

// A UE and a gNB that do what the input says: messages as they should be, broken ones, and noise
// with a valid MAC. No input may abort the AMF or leave something behind.
namespace gstack::core::amf::test {
namespace {

class Script {
 public:
  explicit Script(BytesView input) : input_(input) {}
  bool empty() const { return input_.empty(); }
  uint8_t octet() {
    if (input_.empty()) {
      return 0;
    }
    const uint8_t value = input_.front();
    input_ = input_.subspan(1);
    return value;
  }
  Bytes octets() {
    const size_t size = std::min<size_t>(octet() & 0x3F, input_.size());
    const Bytes out(input_.begin(), input_.begin() + static_cast<std::ptrdiff_t>(size));
    input_ = input_.subspan(size);
    return out;
  }

 private:
  BytesView input_;
};

Bytes noise(Script& script) {
  constexpr std::array<uint8_t, 14> kTypes{0x41, 0x43, 0x45, 0x48, 0x4C, 0x55, 0x57,
                                           0x59, 0x5C, 0x5E, 0x5F, 0x64, 0x67, 0x7F};
  Bytes message{0x7E, 0x00, kTypes[script.octet() % kTypes.size()]};
  const Bytes more = script.octets();
  message.insert(message.end(), more.begin(), more.end());
  return message;
}

void run(BytesView input) {
  Script script(input);
  fakes::fake_security() = {};
  const uint8_t mode = script.octet();
  GmmConfig config;
  config.max_ues = 3;
  Network network(config);
  const fakes::FakeSubscriber subscriber = fakes::make_subscriber(kSupi.imsi);
  network.udm.add(subscriber);
  TestUe ue(subscriber);
  ue.make_auts = [&](const Rand& rand, Sqn sqn) {
    return fakes::FakeAka(ue.keys).make_auts(rand, sqn);
  };

  uint64_t last_id = 0;
  if ((mode & 1) != 0) {  // registered, with keys that are at their end
    fakes::fake_security().first_nas_count = ue.first_count = 0xFFFFFF - 0x20;
    network.initial({++last_id}, ue.initial());
    const auto complete = network.run_until({last_id}, ue, nas::MmType::registration_accept);
    fakes::fake_security().first_nas_count = ue.first_count = 0;
    network.uplink({last_id}, *complete);
  }
  network.voice.checks = (mode & 2) != 0;
  network.voice.answer_at_once = (mode & 4) != 0;
  for (int steps = 0; !script.empty() && steps < 200; ++steps) {
    const uint8_t what = script.octet();
    const ConnectionId id{last_id - std::min<uint64_t>(last_id, what >> 6)};
    const auto kind = static_cast<nas::RegistrationKind>(1 + script.octet() % 3);
    Connection* c = network.gmm.find(id);
    switch (what & 0x1F) {
      case 0:
        ue.leave();
        network.initial({++last_id}, ue.initial(kind));
        break;
      case 1:
        network.initial({++last_id}, noise(script));
        break;
      case 2: {
        Bytes pdu = ue.initial(kind);
        pdu[script.octet() % pdu.size()] ^= static_cast<uint8_t>(1U << (script.octet() & 7));
        network.initial({++last_id}, pdu);
        break;
      }
      case 3:
        network.uplink(id, noise(script));
        break;
      case 4:
        if (ue.security) {
          network.uplink(id,
                         ue.security->protect(noise(script), SecurityHeader::integrity_ciphered));
        }
        break;
      case 5:
        if (ue.security) {
          network.uplink(id, ue.security->protect(noise(script), static_cast<SecurityHeader>(
                                                                     1 + script.octet() % 4)));
        }
        break;
      case 6:
        network.uplink(id, ue.initial(kind));
        break;
      case 7:
        network.gmm.on_context_setup(id, script.octet() % 4 != 0);
        break;
      case 8:
        network.gmm.on_key_update(id, script.octet() % 4 != 0);
        break;
      case 9:
        network.gmm.on_release_request(id, {0, 20}, AnReleaseCause::user_inactivity);
        break;
      case 10:
        network.gmm.on_connection_lost(id);
        break;
      case 11:
        network.advance(std::chrono::seconds(script.octet()));
        break;
      case 12:
        network.gmm.on_radio_capability(id, script.octets(), {});
        break;
      case 13:
        if (c != nullptr && c->state == State::voice_check) {
          network.gmm.on_radio_capability_check(id, script.octet() % 2 != 0);
        }
        break;
      case 14:
        ue.refuse_challenge = static_cast<nas::MmCause>(20 + script.octet() % 7);
        break;
      case 15:
        ue.refuse_challenge.reset();
        ue.wrong_response = script.octet() % 4 == 0;
        break;
      case 16:
        network.udm.auth_vector_faults.fail(Errc::io_error);
        break;
      case 17:
        network.udm.am_data_faults.fail(script.octet() % 2 != 0 ? Errc::not_found : Errc::io_error);
        break;
      case 18:
        if (c != nullptr && c->state == State::registered) {
          nas::ConfigurationUpdateCommand command;
          command.indication = {.acknowledgement_requested = true, .registration_requested = true};
          network.gmm.start_procedure(*c, State::configuration_update, command, 6s);
        }
        break;
      case 19:
        if (c != nullptr && c->state == State::registered) {
          network.gmm.start_procedure(*c, State::deregistration,
                                      nas::NetworkDeregistrationRequest{}, 6s);
        }
        break;
      case 20:
        if (c != nullptr && c->state == State::registered) {
          const auto session = static_cast<uint8_t>(1 + script.octet() % 15);
          if (!c->ue->sessions[session]) {
            network.add_session(c->ue->supi, session);
          }
        }
        break;
      case 21:
        network.procedures.wanted.bits = static_cast<uint16_t>(script.octet() << 1);
        break;
      case 22: {
        std::deque<Bytes>& downlink = network.n2.downlink[id.value];
        network.gmm.on_nas_not_delivered(
            id, downlink.empty() || script.octet() % 4 == 0 ? script.octets() : downlink.back());
        break;
      }
      case 23:
        if (c != nullptr && c->ue != nullptr) {
          network.gmm.end_session(*c->ue, 1 + script.octet() % 15, SmReleaseCause::replaced);
        }
        break;
      case 24:
        network.gmm.on_session_report(id, script.octet(), N2ReleaseResponse{});
        break;
      case 25:
        if (c != nullptr && c->ue != nullptr && c->access_stratum != AccessStratum::none) {
          const auto session = static_cast<uint8_t>(1 + script.octet() % 15);
          const Bytes n1{0x2E, session, 1, 0xC2};
          nas::DlNasTransport message;
          message.payload = BytesView(n1);
          message.pdu_session_id = session;
          const std::array<N2SmRequest, 3> requests{N2SetupRequest{}, N2ModifyRequest{},
                                                    N2ReleaseCommand{}};
          network.gmm.send_session_request(*c, session, encode(message),
                                           requests[script.octet() % requests.size()]);
        }
        break;
      case 26:
        network.gmm.for_each_registered([&](UeContext& ue_context) {
          if (ue_context.connection != nullptr) {
            network.gmm.close(*ue_context.connection, n2_cause::kNasDeregister,
                              AnReleaseCause::other);
          }
        });
        break;
      case 27: {  // without a MAC, in the name of the UE
        const size_t registered = network.gmm.registered_count();
        const int message = script.octet() % 3;
        network.uplink(id, message == 0 && ue.guti ? encode(ue.service_request())
                           : message == 1          ? encode(ue.deregistration())
                                                   : encode(ue.request(kind)));
        GSTACK_ASSERT(network.gmm.registered_count() == registered);
        break;
      }
      default:
        network.run(id, ue);
    }
  }

  // Without a UE everything ends on its own; a registered one that stays connected is released by
  // the gNB.
  network.advance(30min);
  for (uint64_t id = 1; id <= last_id; ++id) {
    network.gmm.on_connection_lost({id});
  }
  network.advance(2h);
  GSTACK_ASSERT(network.gmm.connection_count() == 0);
  GSTACK_ASSERT(network.gmm.registered_count() == 0);
  GSTACK_ASSERT(network.ausf.running() == 0);
  GSTACK_ASSERT(network.wheel.next_expiry_ns() == INT64_MAX);
}

}  // namespace
}  // namespace gstack::core::amf::test

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  gstack::core::amf::test::run({data, size});
  return 0;
}
