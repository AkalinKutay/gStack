#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>

#include "common/buffer/fd_notifier.h"
#include "common/metrics/metrics.h"
#include "common/result.h"
#include "common/rt/rt_path.h"
#include "common/time/slot_clock.h"
#include "common/types.h"
#include "ran/api/interfaces.h"
#include "ran/api/rings.h"
#include "ran/up/drb.h"
#include "ran/up/drb_set.h"
#include "ran/up/queues.h"
#include "ran/up/rate_limit.h"
#include "ran/up/up_events.h"
#include "ran/up/uplink.h"

namespace gstack::ran {

// What src/gnb sets up around ran-up (ran-protocols.md 10.2); everything outlives RanUp.
struct UpPorts {
  IDrbPdcpFactory& pdcp;
  ISdap& sdap;
  IN3Port& n3;       // its sink is events
  UpEvents& events;  // the producer's end of up_evt

  UpCommandRing& up_cmd;
  UlSduRing& ul_sdu;
  RlcStatusRing& rlc_status;
  const DlSduRing& dl_sdu;  // written by pdcp; asked for room only

  FdNotifier& wake;  // of ran-up; whoever writes to one of the first three rings notifies it
  const SlotClock& clock;
};

struct UpLimits {
  up::UplinkLimits uplink;
  // Messages of ul_sdu for DRBs that are still busy with delivering a long run of SDUs
  size_t held_messages = 8192;
};

// The work of ran-up: PDCP of the DRBs, SDAP and N3, with the epochs of ran-protocols.md 9.5.
//
// All bearers share this thread, so the work goes round in short turns: each kind of work has a
// share of the time, and within it the DRBs take turns. What does not fit waits for the next one.
class RanUp final {
 public:
  static Result<std::unique_ptr<RanUp>> create(const UpPorts& ports, const UpLimits& limits = {});
  RanUp(const RanUp&) = delete;
  RanUp& operator=(const RanUp&) = delete;
  // The DRBs that are still open are left to the PDCP factory.
  ~RanUp();

  // The loop of the thread, which owns the pools of pdcp and n3. Sleeps in epoll_wait only. Whoever
  // sets stop notifies UpPorts::wake afterwards.
  GSTACK_RT void run(const std::atomic<bool>& stop) noexcept;
  // One turn. Does not wait; reads the time from the clock only, so with a stepped clock the same
  // input gives the same output. false: the rings have nothing more that could be done now. The
  // socket of N3 may: a message of the path among the packets hides that it was not emptied. run()
  // hears of it from epoll; a stepped driver goes on until a turn has brought no packet either.
  GSTACK_RT bool run_once() noexcept;

 private:
  static constexpr DrbId kMaxDrbId = 29;  // LCID 32 (6.8.6)
  static constexpr uint16_t kNoPlace = 0xFFFF;
  static constexpr size_t kNotYet = 0x10000;  // of accept()

  struct Session {
    PduSessionId id;
    bool refused;  // N3 has not taken the tunnel
  };
  struct Ue {
    Ue() noexcept { places.fill(kNoPlace); }

    UeKey key = kNoUe;
    StaticVector<Session, kMaxDrb> sessions;
    std::array<uint16_t, kMaxDrbId + 1> places{};  // of the open DRBs, by identity
    up::RateLimit integrity_dl;
    uint64_t last_data_us = 0;  // of DRBs that are gone; the others keep their own
  };
  struct ClosedSession {
    UeKey ue;
    PduSessionId session;
  };
  struct UlMessage {  // RlcRxSdu that owns its right
    BearerId bearer{};
    BufferPtr sdu;
    bool barrier = false;
  };
  struct Counters {
    // up_dropped{...}
    metrics::Counter& stale_ul = metrics::counter("up_dropped", "stale_ul");
    metrics::Counter& stale_status = metrics::counter("up_dropped", "stale_status");
    metrics::Counter& no_drb = metrics::counter("up_dropped", "no_drb");  // DL

    metrics::Counter& held = metrics::counter("up_held_messages");
    metrics::Counter& refused_tunnels = metrics::counter("up_refused_tunnels");
    metrics::Histogram& turn_us = metrics::histogram("up_turn_us");
  };

  RanUp(const UpPorts& ports, const UpLimits& limits, int epoll);

  // --- Commands (ran_up_commands.cpp) ------------------------------------------------------------

  // Has a share of the time of its own. false: some are left for the next call, which begins with
  // the one that was not finished.
  bool apply_commands() noexcept;
  // These return false if the time is over before the command is done; the next call with the same
  // command goes on.
  bool apply(const UpCommand& command) noexcept;
  bool add_session(const UpCommand& command) noexcept;
  bool modify_session(const UpCommand& command) noexcept;
  bool open_tunnel(const UpCommand& command, Session& session) noexcept;
  bool add_drb(const UpCommand& command) noexcept;
  bool remove_ue(Ue& ue) noexcept;

  Ue& known_ue(UeKey key) noexcept;
  up::Drb& known_drb(const UpCommand& command) noexcept;
  void remove_session(Ue& ue, PduSessionId id) noexcept;
  static Session* find_session(Ue& ue, PduSessionId id) noexcept;  // nullptr: there is none
  void remove_drb(Ue& ue, DrbId id) noexcept;
  void map_flows(const up::Drb& drb) noexcept;
  template <class Visit>
  void for_each_drb(const Ue& ue, Visit visit) noexcept {  // the open ones
    for (const uint16_t place : ue.places) {
      if (place != kNoPlace) {
        visit(drbs_[place]);
      }
    }
  }
  // Frees the places of closed DRBs and removes the tunnels of closed sessions, except those that
  // still have packets on their way to N3.
  void finish_removals() noexcept;
  bool is_sending(const ClosedSession& session) const noexcept;
  // Send these packets first, of one session or DRB and no others. false: the time is over.
  bool settle(ClosedSession session) noexcept;
  bool settle(size_t place) noexcept;

  // --- One turn ----------------------------------------------------------------------------------

  void start_share() noexcept;
  bool share_left() const noexcept { return ports_.clock.now_ns() < share_end_ns_; }

  Ue* find_ue(UeKey key) noexcept;                     // nullptr: gone, or not here yet
  bool is_gone(UeKey key) const noexcept;              // a later UE has its index
  size_t find_place(const BearerId& bearer) noexcept;  // kNoPlace: there is no such DRB
  // The acceptance rule of 9.5. kNoPlace: the message is old. kNotYet: commands are left that may
  // change that, so the message has to wait, and those behind it in its ring with it.
  size_t accept(BearerId bearer, up::Direction direction, bool barrier) noexcept;

  void take_statuses() noexcept;
  void take_uplink() noexcept;
  bool on_uplink(UlMessage& message) noexcept;  // false: kNotYet; it is as it was
  void take_downlink() noexcept;
  void on_downlink(GtpRxItem& item) noexcept;
  void run_timers() noexcept;
  void tick_drb(size_t place) noexcept;
  void every_second() noexcept;
  void pump() noexcept;
  void send_uplink() noexcept;
  bool has_work() const noexcept;
  int sleep_ms() const noexcept;

  const UpPorts ports_;
  const int epoll_;
  Counters counters_;
  up::Uplink uplink_;
  up::Queues<UlMessage> held_;
  uint64_t now_us_ = 0;
  int64_t share_end_ns_ = 0;
  const up::DrbPorts drb_ports_;

  std::array<Ue, kMaxUe> ues_{};
  std::unique_ptr<up::Drb[]> drbs_;  // kPlaces of them

  // A place is free, open, or closed with packets that are still on their way to N3.
  up::DrbSet free_, open_, closed_;
  StaticVector<ClosedSession, up::kPlaces> closed_sessions_;  // their tunnel is still there

  // Read from their rings and not finished, if the flag is set
  UpCommand command_{};
  RlcStatus status_{};
  UlMessage ul_message_;
  bool command_waits_ = false, status_waits_ = false, ul_waits_ = false;

  up::DrbSet to_tick_, to_pump_;  // what the DRBs wait for
  up::DrbSet bursting_;           // delivered a long run in the last call, and may have more
  size_t tick_turn_ = 0, pump_turn_ = 0, sweep_part_ = 0;
  uint64_t next_sweep_us_ = 0, next_second_us_ = 0, last_report_us_ = 0;
  bool n3_has_more_ = false;
  std::array<GtpRxItem, up::kBatch> received_{};
};

}  // namespace gstack::ran
