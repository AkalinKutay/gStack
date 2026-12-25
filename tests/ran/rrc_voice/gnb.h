#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "common/buffer/fd_notifier.h"
#include "ran/ngap/proc/ngap.h"
#include "ran/pdcp/pdcp.h"
#include "ran/sdap/sdap.h"
#include "ran/up/ran_up.h"
#include "tests/ran/ngap_proc/amf.h"
#include "tests/ran/ngap_proc/support.h"
#include "tests/ran/rrc_ue/network.h"
#include "tests/ran/rrc_voice/n2.h"
#include "tests/ran/rrc_voice/ue_drbs.h"
#include "tests/ran/up/support.h"

// The gNB with all that a call goes through: RRC, NGAP on a real association with an AMF, ran-up
// with PDCP and SDAP. Only ran-slot, L1 and N3 are fakes. The UEs and the AMF share no code with
// the gNB beyond ASN.1 and the PDCP of the SRBs. Needs a network of its own
// (../ngap_proc/main.cpp).
namespace gstack::ran::rrc::test {

// What the network needs before it is made, and what has to outlive it
class FarEnds {
 public:
  FarEnds(const FarEnds&) = delete;
  FarEnds& operator=(const FarEnds&) = delete;

 protected:
  explicit FarEnds(uint16_t bandwidth_mhz);
  ~FarEnds();

  int epoll_;
  ran::test::Pool up_packets_{2304, 4096}, up_large_{9344, 64};

 public:
  ngap::test::Amf amf;

 protected:
  std::optional<ngap::Ngap> ngap_;
};

class Gnb final : public FarEnds, public Network {
 public:
  // A phone has two PDU sessions; a call is a third flow (ims.md 3.1).
  static constexpr PduSessionId kInternet = 1, kIms = 2;
  static constexpr Qfi kDataQfi = 9, kSignallingQfi = 5, kVoiceQfi = 2;

  explicit Gnb(const Options& options = defaults());
  ~Gnb() override;

  // --- Time
  bool run_until(const std::function<bool()>& done);  // false: it does not come true
  void settle();  // all that is on its way arrives; the time of the gNB stands still

  // --- The AMF
  void go_on_air();  // NG Setup and the start of the cell
  // A UE with both sessions. The IMS session protects the integrity of its user plane.
  TestUe& attach();
  uint64_t amf_id_of(const TestUe& ue) const { return ids_.at(&ue).amf; }
  uint32_t ran_id_of(const TestUe& ue) const { return ids_.at(&ue).ran; }
  // A message about the UE: its two identifiers, then `ies`
  void amf_sends(const TestUe& ue, uint8_t procedure, uint8_t criticality,
                 const std::vector<ngap::test::Ie>& ies);
  void amf_sends(const TestUe& ue, const ngap::test::Octets& message);
  // The next message of the gNB about the UE. Fails the test if none comes.
  ngap::test::Amf::Message next_raw(const TestUe& ue);
  ngap::test::Pdu next(const TestUe& ue);
  bool is_silent(const TestUe& ue);  // no message about the UE

  void request_modify(const TestUe& ue, const ngap::test::Octets& transfer, const Bytes& nas = {},
                      PduSessionId session = kIms);
  void request_new_key(TestUe& ue, const KeyOctets& k_gnb);  // UE CONTEXT MODIFICATION REQUEST
  // The list of {session, transfer} in the answer to a modification: done or failed
  ngap::test::Octets modify_answer(const TestUe& ue, bool ok);

  // --- Calls
  // false: the gNB has refused the flow for want of resources.
  bool start_call(TestUe& ue, const N2Flow& flow = kVoiceFlow);
  void end_call(TestUe& ue, unsigned qfi = kVoiceQfi);
  static std::optional<DrbId> drb_of(const TestUe& ue, PduSessionId session, Qfi qfi);

  // --- Data
  // Packets of every flow of the UE in both directions; each arrives, and as it was sent.
  void talk(TestUe& ue, int count = 2);
  void send_dl(const TestUe& ue, PduSessionId session, Qfi qfi, const Bytes& sdu);
  void send_ul(const TestUe& ue, PduSessionId session, Qfi qfi, const Bytes& sdu);
  Bytes next_sdu(size_t octets = 60);  // no two are the same
  struct Received {
    const TestUe* ue;
    DrbId drb;
    Bytes sdu;
  };
  std::vector<Received> at_ues;   // in the order of arrival
  bool acknowledges_data = true;  // RLC of the UEs

  UeDrbs air;
  std::unique_ptr<FdNotifier> ran_up_wake, ran_cp_wake;
  UpEvents events;
  ran::test::FakeN3 n3;
  std::unique_ptr<ISdap> sdap = make_sdap();
  std::unique_ptr<IDrbPdcpFactory> drb_pdcp;
  std::unique_ptr<RanUp> ran_up;

 protected:
  void run_up() override;
  bool run_n2() override;

 private:
  struct Ids {
    uint64_t amf;
    uint32_t ran;
  };
  uint16_t stream_of(const TestUe& ue) const {
    return static_cast<uint16_t>(1 + ran_id_of(ue) % 32);
  }
  bool bring_data_to_ues();

  std::map<const TestUe*, Ids> ids_;
  std::vector<TestUe*> attached_;
  size_t dl_seen_ = 0;
  uint32_t sdus_ = 0;
};

KeyOctets key_of(uint8_t seed);

}  // namespace gstack::ran::rrc::test
