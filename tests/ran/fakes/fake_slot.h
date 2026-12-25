#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <utility>
#include <vector>

#include "ran/api/rings.h"
#include "ran/api/ue_config.h"
#include "tests/ran/fakes/fake_ran.h"

namespace gstack::ran::fakes {

// ran-slot and the UEs behind it as ran-cp and ran-up see them, for tests of RRC: takes l2_cmd,
// dl_srb and dl_sdu, writes l2_evt and all barriers. It keeps no data, only the state of 10.3 and
// 9.5, and aborts on a command that does not fit it. Nothing happens before run(). Random access is
// closed until the first SetAdmission.
class FakeSlot {
 public:
  struct Bearer {
    uint16_t epoch = 0;
    bool dl_open = false;
    std::vector<RlcSdu> held;  // while the DL is closed
    std::optional<uint32_t> last_sn;
    RlcConfig::Mode mode{};
  };
  struct Ue {
    UeKey key{};
    Rnti c_rnti = 0;
    uint16_t active = kNoUeConfig, prepared = kNoUeConfig;
    std::map<Lcid, Bearer> bearers;
    std::set<Lcid> used;  // since the last MAC reset (6.8.6)
    uint16_t last_epoch = 0;
    std::optional<L2Command::Bearers> refresh;  // waits for its Msg3
    bool arriving = false;  // that Msg3 came, but nothing after it yet: the DL is closed
    // Re-established: the UE has released its configuration, and gets the next one in a message,
    // which has come since the ReconfigureUe (6.5).
    bool bare = false, told = false;
    std::optional<L2Event::RlfCause> failed;  // l2.h, RadioLinkFailure; RlcMaxRetx after StopCell
  };
  struct Ccch {
    UeKey ue;
    Rnti tc_rnti;
    bool reject;
    std::vector<uint8_t> message;
  };
  struct DlMessage {
    BearerId bearer;
    uint32_t pdcp_sn;
    std::vector<uint8_t> pdu;
  };
  struct Paged {
    uint16_t sfn;
    std::vector<uint8_t> pcch;
  };

  FakeSlot(FakeRan& ran, Rings& rings, const UeConfigPool& configs)
      : ran_(ran), rings_(rings), configs_(configs) {}
  ~FakeSlot();
  FakeSlot(const FakeSlot&) = delete;
  FakeSlot& operator=(const FakeSlot&) = delete;

  // Applies all commands and takes all SDUs.
  void run();

  // --- The UEs ---
  // Msg3 with a CCCH message: UlCcch. Returns the TC-RNTI.
  Rnti send_ccch(std::span<const uint8_t> message);
  // The UE gave up before Msg4 came, which ran-cp cannot know; StopCell does it to all of them. An
  // answer that comes later goes nowhere.
  void expire(Rnti tc_rnti);
  // Msg3 with a C-RNTI MAC CE. The new C-RNTI of a key refresh makes the bearers change over, once,
  // also if the UE repeats it; the present one of a UE means that it lost its UL resources (2.6).
  // If its link has failed, it recovers or gets no answer, by the cause.
  void send_c_rnti(Rnti c_rnti);
  // A UE that recovers has asked for the grant with an SR.
  void send_srb(UeKey ue, Lcid lcid, std::span<const uint8_t> pdcp_pdu);
  // The UE's RLC has acknowledged everything on this SRB.
  void acknowledge_srb(UeKey ue, Lcid lcid);
  // Any other event; seq, slot and the epoch of a RadioLinkFailure are filled in.
  // RadioLinkRecovered comes from the methods above.
  void send_event(L2Event event);

  bool cell_running() const noexcept { return running_; }
  const Ue& ue(UeKey ue) const;
  bool knows(UeKey ue) const noexcept;
  size_t ue_count() const noexcept { return ues_.size(); }

  std::vector<L2Command> commands;  // the BufferRefs in them are not valid
  std::vector<Ccch> ccch;
  std::vector<DlMessage> dl_srb;  // what the UEs got
  std::vector<DlMessage> dl_sdu;
  size_t dropped = 0;  // SDUs of an old epoch or a UE that is gone, answers to an expired TC-RNTI
  std::vector<Paged> pages;
  std::map<uint8_t, std::vector<uint8_t>> system_info;  // by index
  std::optional<uint32_t> mib;
  std::optional<L2Command::Admission> admission;
  std::optional<phy::ErrorCode> start_error;  // answer to the next StartCell

 private:
  Ue& known(UeKey ue);
  void apply(const L2Command& command);
  void apply_cell(const L2Command& command);
  void add_ue(const L2Command& command);
  void answer_ccch(const L2Command& command);
  void prepare(const L2Command& command);
  void activate(Ue& ue);
  void remove_ue(UeKey key);
  void quiesce(Ue& ue, const L2Command& command);
  void change_over(Ue& ue, const L2Command::Bearers& bearers);
  void resume(Ue& ue, const L2Command::Bearers& bearers);
  void remove_bearers(Ue& ue, const L2Command& command);
  void check_config_count(const Ue& ue);
  const UeL2Config& take_config(uint16_t index);
  void return_config(UeKey ue, uint16_t index);
  void take(const RlcSdu& sdu, std::vector<DlMessage>& to);
  static void reach_ue(Bearer& bearer, const RlcSdu& sdu, std::vector<DlMessage>& to);
  void send_held(Ue& ue);
  void recover(Ue& ue);

  FakeRan& ran_;
  Rings& rings_;
  const UeConfigPool& configs_;
  bool running_ = false;
  std::map<UeIndex, Ue> ues_;
  std::set<uint16_t> held_configs_;
  std::set<Rnti> tc_rntis_, expired_;  // of UEs that wait for Msg4 or did
  Rnti next_tc_rnti_ = kFirstTcRnti;
  std::optional<uint32_t> last_seq_;
  uint32_t next_seq_ = 0;
  std::deque<std::pair<uint32_t, UeKey>> returned_;  // seq of ConfigReleased; read ones go later
};

}  // namespace gstack::ran::fakes
