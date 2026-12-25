#pragma once

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <variant>
#include <vector>

#include "ran/ngap/proc/ngap.h"
#include "tests/ran/fakes/fake_ran.h"
#include "tests/ran/fakes/fake_rrc.h"
#include "tests/ran/ngap_proc/amf.h"
#include "tests/ran/ngap_proc/wire.h"

namespace gstack::ran::ngap::test {

void set_loopback(bool up);

inline constexpr uint64_t kSecond = 1'000'000;  // of Ngap::tick()

inline constexpr unsigned kTac = 0x000ABC;
CellConfig make_cell();
NgapConfig make_node();
// User Location Information of a UE in this cell
Octets location(unsigned tac = kTac);

// ProcedureCode and ProtocolIE-ID, 9.4.7
namespace procedure {
inline constexpr uint8_t kAmfConfigurationUpdate = 0, kAmfStatusIndication = 1, kDownlinkNas = 4,
                         kErrorIndication = 9, kInitialContextSetup = 14, kInitialUeMessage = 15,
                         kNasNonDelivery = 19, kNgReset = 20, kNgSetup = 21, kOverloadStart = 22,
                         kOverloadStop = 23, kPaging = 24, kSessionModify = 26,
                         kSessionRelease = 28, kSessionSetup = 29, kSessionNotify = 30,
                         kRanConfigurationUpdate = 35, kContextModification = 40,
                         kContextRelease = 41, kContextReleaseRequest = 42, kCapabilityCheck = 43,
                         kCapabilityInfo = 44, kUplinkNas = 46;
}
namespace ie {
inline constexpr unsigned kAllowedNssai = 0, kAmfName = 1, kOverloadResponse = 2, kAmfUeId = 10,
                          kCause = 15, kDiagnostics = 19, kDefaultPagingDrx = 21, kFiveGSTmsi = 26,
                          kGlobalRanNodeId = 27, kGuami = 28, kImsVoice = 30, kNasPdu = 38,
                          kNewAmfUeId = 40, kPagingDrx = 50, kSessionsFailedModify = 54,
                          kSessionsFailedSetupInContext = 55, kSessionsFailedSetup = 58,
                          kSessionsInReleaseComplete = 60, kSessionsModify = 64,
                          kSessionsModified = 65, kSessionsNotify = 66,
                          kSessionsReleasedNotify = 67, kSessionsReleased = 70,
                          kSessionsSetupInContext = 71, kSessionsSetInContext = 72,
                          kSessionsSetup = 74, kSessionsSet = 75, kSessionsRelease = 79,
                          kPlmnSupport = 80, kRanNodeName = 82, kRanUeId = 85, kResetType = 88,
                          kEstablishmentCause = 90, kSecurityKey = 94, kServedGuamis = 96,
                          kRelativeCapacity = 86, kSupportedTas = 102, kPagingAreas = 103,
                          kTimeToWait = 107, kUeAmbr = 110, kConnections = 111,
                          kContextRequest = 112, kUeIds = 114, kPagingIdentity = 115,
                          kUeCapability = 117, kSecurityCapabilities = 119, kUnavailable = 120,
                          kLocation = 121, kSessionsInReleaseRequest = 133,
                          kSessionsFailedInContextFailure = 132, kCapabilityWanted = 228;
}

// ran-cp with NGAP, the fake RRC and an AMF on the other side of a real association. The time of
// tick() is the test's; SCTP has its own.
class NgapTest : public testing::Test {
 public:
  ~NgapTest() override;

 protected:
  NgapTest();

  // One turn of the event loop of ran-cp, then one of the AMF
  void step(int wait_ms = 5);
  // false: `done` was not true within some seconds.
  bool run_until(const std::function<bool()>& done);
  void run_quietly();  // long enough for everything that is on its way
  // Lets the time of ran-cp pass in one step.
  void pass(uint64_t us);

  // The next message of the gNB; fails the test if none comes. `stream`: where it has to come.
  Pdu next(uint16_t stream = 0);
  void expect_silence();  // no message of the gNB

  // NG Setup, from the start or after a loss, up to AmfAvailable
  void set_up_ng();
  Pdu setup_response() const;

  UeKey attach(uint16_t index, uint16_t generation = 1);  // up to the INITIAL UE MESSAGE
  // Its RAN UE NGAP ID, from the INITIAL UE MESSAGE
  uint32_t ran_id_of(UeKey ue) const { return ran_ids_.at(static_cast<size_t>(ue.index)); }
  uint16_t stream_of(UeKey ue) const { return static_cast<uint16_t>(1 + ran_id_of(ue) % 32); }
  uint64_t amf_id_of(UeKey ue) const { return 0x1000 + static_cast<uint64_t>(ue.index); }

  // A message about the UE: the two identifiers, then `ies`.
  Pdu about(UeKey ue, uint8_t type, uint8_t code, uint8_t criticality,
            const std::vector<Ie>& ies) const;
  void amf_sends(UeKey ue, const Pdu& pdu) { amf.send(stream_of(ue), pdu); }
  // The gNB's messages have the identifiers with this criticality.
  Pdu answer(UeKey ue, uint8_t type, uint8_t code, uint8_t id_criticality,
             const std::vector<Ie>& ies) const;

  // DOWNLINK NAS TRANSPORT, which gives the UE its AMF UE NGAP ID
  void send_downlink_nas(UeKey ue, const Octets& message = {0x7E, 0x00, 0x56});
  // An attached UE with a context and with PDU session `session` of one QoS flow 1, if not 0
  UeKey make_active(uint16_t index, PduSessionId session = 0);
  // UE CONTEXT RELEASE COMMAND
  static Pdu release_command(uint64_t amf, std::optional<uint32_t> ran);
  Pdu release_command(UeKey ue) const { return release_command(amf_id_of(ue), ran_id_of(ue)); }
  // Of the gNB
  static Pdu error_indication(std::optional<uint64_t> amf, std::optional<uint32_t> ran, Cause why,
                              const std::optional<Diagnostics>& report = {});
  static Pdu gnb_reset(Cause why, const Connection& connection);  // NG RESET
  Pdu context_setup_request(UeKey ue, const std::vector<Ie>& more = {},
                            std::optional<Octets> sessions = {}) const;

  // The last message to RRC, which has to be of this kind
  template <class T>
  const T& last() const {
    static const T kNone{};
    if (rrc.from_ngap.empty() || !std::holds_alternative<T>(rrc.from_ngap.back().msg)) {
      ADD_FAILURE() << "RRC did not get this message last";
      return kNone;
    }
    return std::get<T>(rrc.from_ngap.back().msg);
  }
  template <class T>
  size_t count() const {
    size_t found = 0;
    for (const NgapToRrc& message : rrc.from_ngap) found += std::holds_alternative<T>(message.msg);
    return found;
  }
  // Waits for the next one of this kind; valid until RRC gets another message.
  template <class T>
  const T& rrc_gets() {
    EXPECT_TRUE(run_until([&] {
      return rrc.from_ngap.size() > rrc_seen_ &&
             std::holds_alternative<T>(rrc.from_ngap.back().msg);
    }));
    rrc_seen_ = rrc.from_ngap.size();
    return last<T>();
  }

  fakes::FakeRan ran;
  fakes::FakeRrc rrc{ran};
  Amf amf;
  size_t watched = 0;  // associations that the gNB has started
  uint64_t now_us = 5 * kSecond;
  std::optional<Ngap> ngap;

 private:
  int epoll_;
  size_t rrc_seen_ = 0;
  std::vector<uint32_t> ran_ids_ = std::vector<uint32_t>(kMaxUe);
};

// --- Sessions ---------------------------------------------------------------------------------

struct SessionItem {
  unsigned id;
  Octets transfer;
  std::optional<Octets> nas = {};
};
// PDUSessionResourceSetupListSUReq and ...CxtReq, S-NSSAI 1
Octets sessions_to_set_up(const std::vector<SessionItem>& sessions);
// PDUSessionResourceModifyListModReq; `slice`: a new S-NSSAI for each
Octets sessions_to_modify(const std::vector<SessionItem>& sessions,
                          std::optional<Slice> slice = {});
// The lists of {session, transfer} in the other messages, and those without a transfer
Octets session_list(const std::vector<std::pair<unsigned, Octets>>& sessions);
Octets session_ids(const std::vector<unsigned>& sessions);

// Of an IPv4 session with one non-GBR flow
Octets setup_request_transfer(unsigned qfi);
// `ies`: those in front of the lists of flows
Octets modify_request_transfer(const std::vector<unsigned>& add,
                               const std::vector<unsigned>& without_qos,
                               const std::vector<unsigned>& release, std::vector<Ie> ies = {});
Octets cause_transfer(Cause cause);  // of a release command and of a released session
// With the DL end that FakeRrc gives its sessions
Octets setup_response_transfer(uint32_t teid, const std::vector<unsigned>& flows);
Octets modify_response_transfer(const std::vector<unsigned>& flows,
                                const std::vector<FailedFlow>& failed = {});
Octets unsuccessful_transfer(Cause cause);

}  // namespace gstack::ran::ngap::test
