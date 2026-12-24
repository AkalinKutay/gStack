#pragma once

#include <gtest/gtest.h>

#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "common/time/timer_wheel.h"
#include "core/nas/codec.h"
#include "core/smf/session/session_manager.h"
#include "tests/core/fakes/fake_amf.h"
#include "tests/core/fakes/fake_core.h"
#include "tests/core/fakes/fake_pcf.h"
#include "tests/core/fakes/fake_udm.h"
#include "tests/core/fakes/fake_upf.h"

namespace gstack::core::smf::test {

using fakes::FakeAmfN1N2;

inline const Supi kSupi{"001010000000001"};
inline const PduSessionKey kInternet{kSupi, 1};
inline const PduSessionKey kIms{kSupi, 2};
inline constexpr GtpTunnel kGnb{{0x7F000002}, 0x77};
inline constexpr GtpTunnel kGnb2{{0x7F000002}, 0x78};
inline constexpr Ipv4 kInternetNet{0x0A2D0000};  // 10.45.0.0
inline constexpr Ipv4 kImsNet{0x0A2E0000};       // 10.46.0.0
inline constexpr Ipv4 kPcscf{0x0A2E0001};
inline constexpr uint8_t kPti = 7;

// Hex digits, spaces allowed
Bytes from_hex(std::string_view hex);
std::string to_hex(BytesView octets);

// Group and value of the cause; fails the test if `n2` is no release command.
std::pair<int, int> release_cause(const std::optional<N2SmRequest>& n2);

// Fails the test and returns {} if there is no such message in `n1`.
nas::DownlinkSm decode(const std::optional<Bytes>& n1);
template <class Message>
Message expect_message(const std::optional<Bytes>& n1) {
  const nas::DownlinkSm message = decode(n1);
  const auto* const expected = std::get_if<Message>(&message);
  EXPECT_NE(expected, nullptr) << (n1 ? to_hex(*n1) : "no message");
  return expected != nullptr ? *expected : Message{};
}
template <class Message>
Bytes encode(const Message& message) {
  Bytes out;
  EXPECT_TRUE(nas::append(message, out));
  return out;
}

QosFlow voice_flow(uint64_t rate = 56'000);
// The rule and the flow of a call as the owner of the dynamic flows sends them; `id` is that of
// both.
Modification add_voice(uint64_t rate = 56'000, uint8_t id = 2);
Modification remove_voice(OnIdle on_idle = OnIdle::page);

// Copies the notifications; aborts if one does not come from the event queue.
class RecordingObserver final : public SessionObserver {
 public:
  struct Answered {
    SmContextRef ref;
    ModificationId id;
    std::vector<Qfi> accepted, failed;
  };
  struct Finished {
    SmContextRef ref;
    ModificationId id;
    ModificationOutcome outcome = ModificationOutcome::completed;
  };
  struct Released {
    SmContextRef ref;
    PduSessionKey key;
    bool ims = false;
    std::optional<SmReleaseCause> cause;
  };

  explicit RecordingObserver(fakes::FakeCore& core) : core_(core) {}
  void on_flows_answered(SmContextRef ref, ModificationId id, const FlowList& accepted,
                         const FailedList& failed) override;
  void on_modification_finished(SmContextRef ref, ModificationId id,
                                ModificationOutcome outcome) override;
  void on_flows_lost(SmContextRef ref, const std::vector<Qfi>& flows) override;
  void on_user_plane(SmContextRef ref, UpChange change) override;
  void on_session_released(SmContextRef ref, const PduSessionKey& key, bool ims,
                           std::optional<SmReleaseCause> cause) override;

  std::vector<Answered> answered;
  std::vector<Finished> finished;
  std::vector<std::vector<Qfi>> lost;
  std::vector<UpChange> user_plane;
  std::vector<Released> released;

 private:
  fakes::FakeCore& core_;
};

SmfConfig default_config();

// What the AMF hands over for a PDU SESSION ESTABLISHMENT REQUEST
struct SessionRequest {
  PduSessionKey key = kInternet;
  std::string dnn;
  nas::EstablishmentRequest message;
  RequestType type = RequestType::initial;
  SNssai snssai;
};

// The SMF among the fakes, with one subscriber that has both data networks.
class World {
 public:
  explicit World(SmfConfig config = default_config());
  ~World();
  World(const World&) = delete;
  World& operator=(const World&) = delete;

  // ---- The AMF side ----
  using Request = SessionRequest;
  CreateSmResponse create(Request request = {});
  // The gNB has not answered yet.
  SmContextRef establishing(const PduSessionKey& key = kInternet);
  SmContextRef open(const PduSessionKey& key = kInternet);
  SmContextRef idle(const PduSessionKey& key = kInternet,
                    AnReleaseCause cause = AnReleaseCause::user_inactivity);

  SmResponse uplink(SmContextRef ref, const Bytes& n1);
  SmResponse report(SmContextRef ref, const N2SmReport& n2);
  SmResponse accept_setup(SmContextRef ref, std::initializer_list<Qfi> accepted,
                          std::initializer_list<Qfi> failed = {}, GtpTunnel gnb = kGnb);
  SmResponse activate(SmContextRef ref);
  SmResponse deactivate(SmContextRef ref, AnReleaseCause cause = AnReleaseCause::other);

  // ---- The UE ----
  static Bytes release_request(uint8_t psi = 1, uint8_t pti = kPti);
  static Bytes release_complete(uint8_t psi = 1, uint8_t pti = kPti);
  static Bytes modification_request(uint8_t psi = 1, uint8_t pti = kPti);
  static Bytes modification_complete(uint8_t psi = 1, uint8_t pti = 0);
  static Bytes command_reject(uint8_t psi = 1, uint8_t pti = 0);
  static Bytes status(nas::SmCause cause, uint8_t pti, uint8_t psi = 1);

  void run_events() { core_.run_events(); }
  void use_up_timers();
  // In steps of one second, with the events of each
  void pass_seconds(int seconds);
  // Without a session: inactive
  SmState state(SmContextRef ref) const;
  TunnelState tunnel(SmContextRef ref) const;
  const Session& session(SmContextRef ref) const;
  const SessionRules& rules(SmContextRef ref) const { return upf_.rules(session(ref).up_id); }
  const N1N2Message& last_transfer() const { return amf_.transfer_calls.back().message; }
  // Nothing of the session is left in any module.
  void expect_gone(SmContextRef ref, const PduSessionKey& key = kInternet);

  fakes::FakeCore core_;
  int64_t now_ns_ = 0;
  TimerWheel timers_{64, 10'000'000, 0};
  fakes::FakeUdm udm_{core_};
  fakes::FakeSmPolicyControl pcf_{core_};
  fakes::FakeUserPlane upf_{core_};
  FakeAmfN1N2 amf_{core_};
  RecordingObserver observer_{core_};
  SessionManager smf_;
};

class SmfTest : public testing::Test, protected World {
 protected:
  explicit SmfTest(SmfConfig config = default_config()) : World(std::move(config)) {}
};

}  // namespace gstack::core::smf::test
