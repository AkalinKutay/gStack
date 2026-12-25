#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <vector>

#include "ran/api/interfaces.h"
#include "tests/ran/fakes/fake_ngap.h"
#include "tests/ran/fakes/fake_ran.h"

namespace gstack::ran::fakes {

// RRC and the UEs behind it, for tests of NGAP, of the SRB PDCP (as ISrbSink) and of the ran-cp
// loop. It never answers from inside on_ngap(), as the real one needs the UE's answer first:
// answer_next() does, for one request after the other. While the link of a UE has failed its
// requests wait, except for its release; after 5 s without RadioLinkRecovered tick() asks NGAP to
// release it (ran-protocols.md 2.12).
class FakeRrc final : public IRrc {
 public:
  struct Ue {
    InitialUeInfo initial;
    Sessions sessions;
    std::optional<uint64_t> failed_us;  // when RadioLinkFailure came, by the last tick()
    bool release_requested = false;
  };
  struct SrbMessage {
    UeKey ue;
    Lcid lcid;
    std::vector<uint8_t> bytes;
  };
  struct UlSrb {
    BearerId bearer;
    bool barrier;
    std::vector<uint8_t> bytes;
  };

  explicit FakeRrc(FakeRan& ran) : ran_(ran) {}
  void set_ngap(INgap* ngap) noexcept { ngap_ = ngap; }

  // A UE has sent RRCSetupComplete.
  void attach(const InitialUeInfo& info);
  // Every other call to NGAP that a test makes in the name of RRC.
  void call(const std::function<void(INgap&)>& f);

  // Answers the oldest request like an RRC that has room for everything: what the request asks for
  // succeeds unless the session exists already, does not exist or is named twice.
  void answer_next();
  void answer_all();  // those that can be answered now
  size_t waiting() const noexcept { return requests_.size(); }
  bool knows(UeKey ue) const noexcept;
  const Ue& ue(UeKey ue) const;
  size_t ue_count() const noexcept { return ues_.size(); }

  std::vector<NgapToRrc> from_ngap;
  std::vector<L2Event> l2_events;             // the BufferRef in UlCcch is not valid
  std::vector<std::vector<uint8_t>> ul_ccch;  // the messages of the UlCcch events
  std::vector<UlSrb> ul_srb;
  std::vector<UpEvent> up_events;
  std::vector<SrbMessage> srb_sdus;
  std::vector<std::pair<UeKey, Lcid>> srb_integrity_failures;
  std::vector<std::pair<UeKey, Lcid>> srbs_stuck;
  std::vector<bool> radio, admission;
  // Inside on_srb_sdu(), where RRC changes the security of the bearer.
  std::function<void(UeKey, Lcid, std::span<const uint8_t>)> on_srb;

  void on_ngap(const NgapToRrc& message) override;
  void on_l2(const L2Event& event) override;
  void on_ul_srb(const RlcRxSdu& sdu) override;
  void on_up(const UpEvent& event) override;
  void tick(uint64_t now_us) override;
  void set_radio(bool available) override;
  void set_admission(bool allowed) override;
  void on_srb_sdu(UeKey ue, Lcid lcid, const BufferView& message) override;
  void on_srb_integrity_failure(UeKey ue, Lcid lcid) override;
  void on_srb_stuck(UeKey ue, Lcid lcid) override;

 private:
  std::vector<SessionResult> set_up(Ue& ue, const std::vector<SessionSetup>& sessions);
  std::vector<SessionResult> modify(Ue& ue, const std::vector<SessionModify>& sessions);
  void release(UeKey ue);
  // The oldest request that can be answered; the end if there is none.
  std::deque<NgapToRrc>::iterator next_request();

  FakeRan& ran_;
  INgap* ngap_ = nullptr;
  bool in_ngap_ = false;
  std::map<UeIndex, Ue> ues_;
  std::deque<NgapToRrc> requests_;
  uint32_t next_teid_ = 1;
  std::optional<uint64_t> now_us_;
};

}  // namespace gstack::ran::fakes
