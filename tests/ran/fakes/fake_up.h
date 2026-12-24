#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "ran/api/rings.h"
#include "tests/ran/fakes/fake_ran.h"

namespace gstack::ran::fakes {

// ran-up as ran-cp sees it, for tests of RRC: takes up_cmd and the barriers of FakeSlot, writes
// up_evt. It carries no data, only the state of ran-protocols.md 10.3 and 9.5, and aborts on a
// command that does not fit it. Nothing happens before run().
class FakeUp {
 public:
  struct Drb {
    PduSessionId session = 0;
    uint16_t tx_epoch = 0, rx_epoch = 0;
    std::deque<UpCommand::Reestablish> waiting;  // no barrier yet, or in one direction only
    PdcpConfig pdcp{};
    SdapConfig sdap{};
    SecurityConfig tx_security{}, rx_security{};
  };
  struct Ue {
    UeKey key{};
    std::map<PduSessionId, UpCommand::Tunnel> sessions;
    std::map<DrbId, Drb> drbs;
    // The last keys of every identity (6.8.6). A new key of a UE without a DRB shows only here.
    std::map<DrbId, std::array<uint8_t, 32>> used;
    std::optional<std::pair<UpCommand::Type, uint16_t>> last_event;  // that took a new epoch
    uint32_t integrity_max_kbps_dl = 0;
  };

  FakeUp(FakeRan& ran, Rings& rings) : ran_(ran), rings_(rings) {}

  // Applies all commands, then takes the barriers.
  void run();

  // Applied is made by run(). seq is filled in.
  void send_event(UpEvent event);
  // An SDU towards the UE, with the epoch of the sender.
  void send_dl(UeKey ue, DrbId drb, std::span<const uint8_t> pdcp_pdu);

  bool knows(UeKey ue) const noexcept;
  const Ue& ue(UeKey ue) const;
  size_t ue_count() const noexcept { return ues_.size(); }

  std::vector<UpCommand> commands;

 private:
  Ue& known(UeKey ue);
  void apply(const UpCommand& command);
  void add_tunnel(const UpCommand& command);
  void add_drb(Ue& ue, const UpCommand& command);
  static void check_flows(const Ue& ue, const UpCommand& command);
  static void take_epoch(Ue& ue, UpCommand::Type type, uint16_t epoch);
  // The new epoch of one direction of the DRB.
  void barrier(const BearerId& bearer, uint16_t Drb::*epoch, SecurityConfig Drb::*security);

  FakeRan& ran_;
  Rings& rings_;
  std::map<UeIndex, Ue> ues_;
  std::optional<uint32_t> last_seq_;
  uint32_t next_seq_ = 0;
};

}  // namespace gstack::ran::fakes
