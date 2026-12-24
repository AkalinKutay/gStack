#pragma once

#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "core/amf/gmm/gmm.h"
#include "tests/core/fakes/fake_ausf.h"
#include "tests/core/fakes/fake_core.h"
#include "tests/core/fakes/fake_smf.h"
#include "tests/core/fakes/fake_udm.h"

namespace gstack::core::amf::test {

using namespace std::chrono_literals;

inline const PlmnId kPlmn{"001", "01"};
inline const Supi kSupi{"001010123456789"};

// UE end of a NAS security context, written from TS 24.501 4.4 and TS 33.501 6.4; the two
// algorithms come from nas_end_toy.cpp or nas_end_openssl.cpp.
class NasEnd {
 public:
  NasEnd(const Key256& kamf, IntegrityAlg integrity, CipherAlg ciphering, uint32_t first_count = 0)
      : ul_count(first_count),
        dl_count(first_count),
        kamf_(kamf),
        integrity_(integrity),
        ciphering_(ciphering) {}

  Bytes protect(BytesView plain, SecurityHeader header);
  // Empty: wrong MAC
  std::optional<Bytes> unprotect(BytesView pdu);
  // Value part of the NAS message container of the next message
  Bytes cipher(BytesView plain) const { return crypt(ul_count, false, plain); }

  uint32_t ul_count, dl_count;  // of the next message

 private:
  Bytes crypt(uint32_t count, bool downlink, BytesView data) const;
  std::array<uint8_t, 4> mac(uint32_t count, bool downlink, BytesView covered) const;

  Key256 kamf_;
  IntegrityAlg integrity_;
  CipherAlg ciphering_;
};

template <class Message>
Bytes encode(const Message& message) {
  Bytes plain;
  GSTACK_ASSERT(nas::append(message, plain));
  return plain;
}

// Null scheme: the MSIN in BCD (TS 23.003 2.2B, TS 24.501 9.11.3.4)
Suci null_suci(const Supi& supi, const PlmnId& home);
nas::SuciIdentity identity_of(const Suci& suci);  // views `suci`

// A UE that follows TS 24.501 5.4 and 5.5.1. What it does wrong a test sets in the public members.
class TestUe {
 public:
  explicit TestUe(const fakes::FakeSubscriber& subscriber);

  // Every element that a phone sends. The storage of the views is static.
  nas::RegistrationRequest request(nas::RegistrationKind kind) const;
  // As initial NAS message (4.4.6): cleartext elements, and the whole message in the container if
  // there is a security context.
  Bytes initial(const nas::RegistrationRequest& message);
  Bytes initial(nas::RegistrationKind kind = nas::RegistrationKind::initial) {
    return initial(request(kind));
  }
  nas::UeDeregistrationRequest deregistration(bool switch_off = false) const;
  nas::ServiceRequest service_request() const;  // needs a 5G-GUTI
  // On a connection with secure exchange of NAS messages
  template <class Message>
  Bytes secured(const Message& message) {
    return security->protect(encode(message), SecurityHeader::integrity_ciphered);
  }
  // Deals with one downlink message. Empty: no answer.
  std::optional<Bytes> receive(BytesView pdu);
  // Lets go of the NAS connection.
  void leave() { secure = false; }

  const Supi supi;
  nas::UeSecurityCapability capability{{0xE0, 0xE0, 0xE0, 0xE0}, 4};  // 0, 1 and 2 of each
  Suci suci;
  AkaKeys keys;
  Sqn sqn_ms = 0;
  std::optional<NasEnd> security;
  uint8_t ngksi = nas::KeySetId::kNone;
  std::optional<nas::Guti> guti;
  bool secure = false;

  // Received
  std::vector<nas::MmType> received;
  std::vector<Bytes> plain;  // the messages in `received`
  std::vector<bool> was_protected;
  std::optional<nas::MmCause> reject_cause;
  Key256 kamf;  // of the last 5G AKA

  // Behaviour
  bool wrong_response = false;                   // RES*
  bool ignores_replayed_capability = false;      // a UE without the check of 5.4.2.3
  std::optional<nas::MmCause> refuse_challenge;  // whatever the challenge is
  std::function<void(nas::SecurityModeComplete&)> change_complete;
  std::function<Auts(const Rand&, Sqn)> make_auts;  // f1* and f5* of the USIM
  bool answers = true;
  uint32_t first_count = 0;  // first NAS COUNT of new security contexts, as in FakeSecurity

 private:
  std::optional<Bytes> authenticate(const nas::AuthenticationRequest& request);
  std::optional<Bytes> take_security(BytesView pdu);
  Bytes send(const Bytes& message);

  Bytes last_request_;
  bool request_was_plain_ = false;
  std::optional<Key256> new_kamf_;
};

// The gNB. It aborts the test if the AMF breaks core-network.md 2.5 or TS 24.501 4.4.4.2.
class FakeN2 final : public N2Port {
 public:
  struct Setup {
    ConnectionId id;
    ContextSetup setup;
  };
  struct KeyUpdate {
    ConnectionId id;
    Key256 kgnb;
    nas::UeSecurityCapability capability;
  };
  struct Release {
    ConnectionId id;
    NgapCause cause;
  };
  struct Sessions {
    ConnectionId id;
    std::vector<SessionSetup> sessions;
    BitRates ue_ambr;
  };

  void send_nas(ConnectionId id, BytesView nas) override;
  void setup_context(ConnectionId id, const ContextSetup& setup) override;
  void update_key(ConnectionId id, const Key256& kgnb,
                  const nas::UeSecurityCapability& capability) override;
  void release(ConnectionId id, NgapCause cause) override;
  void setup_sessions(ConnectionId id, BytesView nas, const std::vector<SessionSetup>& sessions,
                      const BitRates& ue_ambr) override;
  void release_sessions(ConnectionId id, BytesView nas,
                        const std::vector<SessionRelease>& sessions) override;
  void modify_sessions(ConnectionId id, const std::vector<SessionModify>& sessions) override;
  void page(const Paging&) override {}
  void check_radio_capability(ConnectionId, BytesView) override {}

  bool released(ConnectionId id) const;

  struct SessionReleases {
    ConnectionId id;
    std::vector<SessionRelease> sessions;
  };

  struct Modification {
    ConnectionId id;
    std::vector<SessionModify> sessions;
  };

  std::vector<SessionReleases> session_releases;
  std::vector<Modification> modifications;
  std::map<uint64_t, std::deque<Bytes>> downlink;  // NAS PDUs that the UE has not seen yet
  std::vector<Setup> setups;
  std::vector<KeyUpdate> key_updates;
  std::vector<Release> releases;
  std::vector<Sessions> session_setups;
};

// The least that amf/service will do.
class FakeProcedures final : public ConnectionProcedures {
 public:
  void on_service_request(Connection& c, const nas::ServiceRequest& request) override;
  void on_deregistration_request(Connection& c,
                                 const nas::UeDeregistrationRequest& request) override;
  void on_deregistration_accept(Connection& c) override;
  void on_configuration_update_complete(Connection& c) override;
  void on_procedure_failed(Connection& c, State state) override;
  void on_procedure_aborted(Connection&, State state) override { aborted.push_back(state); }
  void on_ul_nas_transport(Connection&, const nas::UlNasTransport&) override { ++transports; }
  void on_nas_not_delivered(Connection&, uint8_t id) override { not_delivered.push_back(id); }
  void request_registration(UeContext& ue) override { to_register.push_back(ue.supi); }
  void on_session_report(Connection&, uint8_t id, const N2SmReport&) override {
    session_reports.push_back(id);
  }
  nas::PduSessionSet wanted_sessions(const UeContext&) override { return wanted; }
  Bytes first_message(UeContext&, uint8_t id, std::optional<Bytes> n1) override;
  void on_session_ended(UeContext&, uint8_t id) override { ended_sessions.push_back(id); }
  void keep_message(UeContext&, uint8_t id, Bytes n1) override { kept[id] = std::move(n1); }
  void on_connected(Connection&) override { ++connected; }
  void on_idle(UeContext&) override { ++idle; }
  void on_deregistered(UeContext&) override { ++deregistered; }

  bool answers_service_requests = true;
  nas::PduSessionSet wanted;
  std::map<uint8_t, Bytes> kept;  // N1 by PDU session
  int service_requests = 0, deregistration_requests = 0, transports = 0;
  int connected = 0, idle = 0, deregistered = 0;
  std::vector<State> aborted, failed;
  std::vector<uint8_t> session_reports, ended_sessions;
  std::vector<uint8_t> not_delivered;
  std::vector<Supi> to_register;
};

class FakeVoice final : public VoiceSupport {
 public:
  bool needs_check(const UeContext& ue) override {
    return checks && !ue.ims_voice_supported.has_value();
  }
  void start_check(Connection& c) override;
  void cancel_check(Connection&) override { ++cancelled; }
  void on_check_response(Connection& c, bool ims_voice_supported) override;
  bool grant(const UeContext& ue) override { return ue.ims_voice_supported.value_or(false); }

  bool checks = false;
  bool answer_at_once = false;
  int started = 0, cancelled = 0;
};

inline constexpr ConnectionId kFirst{1}, kSecond{2};
inline const nas::Tai kTai{nas::Plmn{{0x00, 0xF1, 0x10}}, 1};

class Network {
 public:
  explicit Network(GmmConfig config = {}, RandomSource random = secure_random);

  // One step each
  void initial(ConnectionId id, Bytes pdu, const nas::Tai& tai = kTai);
  void uplink(ConnectionId id, Bytes pdu, const nas::Tai& tai = kTai);
  std::optional<Bytes> next(ConnectionId id);
  // The UE gets the next message; its answer, if there is one, goes to the AMF. false: no message
  bool step(ConnectionId id, TestUe& ue);
  // Until neither side has something to say; the gNB accepts what it is asked for.
  void run(ConnectionId id, TestUe& ue);
  // Until the UE has got a message of this type. Returns its answer, which the AMF has not seen.
  std::optional<Bytes> run_until(ConnectionId id, TestUe& ue, nas::MmType type);
  void advance(std::chrono::milliseconds time);
  // Initial message and everything after it
  void attach(ConnectionId id, TestUe& ue,
              nas::RegistrationKind kind = nas::RegistrationKind::initial) {
    ue.leave();
    initial(id, ue.initial(kind));
    run(id, ue);
  }
  void release(ConnectionId id, TestUe& ue,
               AnReleaseCause cause = AnReleaseCause::user_inactivity) {
    gmm.on_release_request(id, {0, 20}, cause);
    ue.leave();
  }
  // Adds a session to a registered UE.
  SmContextRef add_session(const Supi& supi, uint8_t pdu_session_id);
  State state(ConnectionId id) const {
    const Connection* c = gmm.find(id);
    return c != nullptr ? c->state : State::deregistered;
  }

  fakes::FakeCore core;
  fakes::FakeUdm udm{core};
  fakes::FakeAusf ausf{core, udm};
  fakes::FakeSmf smf{core};
  FakeN2 n2;
  FakeProcedures procedures;
  FakeVoice voice;
  TimerWheel wheel;
  Gmm gmm;

 private:
  int64_t now_ns_ = 0;
};

// The last message that the UE has received; it views `ue.plain`.
template <class Message>
Message last(const TestUe& ue) {
  const nas::Decoded<nas::DownlinkMm> decoded = nas::decode_downlink_mm(ue.plain.back());
  GSTACK_ASSERT(decoded && std::holds_alternative<Message>(*decoded.message));
  return std::get<Message>(*decoded.message);
}

std::string hex(BytesView octets);

}  // namespace gstack::core::amf::test
