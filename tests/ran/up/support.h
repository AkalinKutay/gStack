#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "common/buffer/fd_notifier.h"
#include "common/rt/guard.h"
#include "common/time/slot_clock.h"
#include "ran/api/interfaces.h"
#include "ran/api/rings.h"
#include "ran/sdap/sdap.h"
#include "ran/up/ran_up.h"
#include "tests/ran/fakes/fake_ran.h"
#include "tests/ran/gtpu/support.h"

namespace gstack::ran::test {

inline constexpr UeKey kUe{UeIndex{3}, 7};
inline constexpr UeKey kOtherUe{UeIndex{4}, 1};
inline constexpr PduSessionId kSession = 5;
inline constexpr DrbId kDrb = 1;
inline constexpr Qfi kQfi = 9;

// --- Time ----------------------------------------------------------------------------------------

// A stepped clock: time stands still during a turn.
class Time {
 public:
  Time() { advance_us(0); }
  void advance_us(uint64_t us) {
    now_us_ += us;
    clock_.observe(static_cast<SampleTime>(now_us_));
  }
  uint64_t now_us() const noexcept { return now_us_; }
  const SlotClock& clock() const noexcept { return clock_; }

 private:
  // One sample is 1 us.
  SlotClock clock_{SlotClock::Mode::stepped, 1'000'000, 500, 0};
  uint64_t now_us_ = 1'000'000;
};

// --- Commands ------------------------------------------------------------------------------------

GtpTunnel tunnel_to_upf(uint32_t teid);
UpCommand command(UpCommand::Type type, UeKey ue, PduSessionId session = 0, DrbId drb = 0);
UpCommand add_session(UeKey ue, PduSessionId session, uint32_t teid = 0x1000);
// AM with SDAP header in UL, carries kQfi; NEA2 and, on request, NIA2.
UpCommand add_drb(UeKey ue, PduSessionId session, DrbId drb, uint16_t epoch,
                  bool integrity = false);
UpCommand reestablish(const UpCommand& add_drb, uint16_t epoch);
SecurityConfig security(bool integrity, uint32_t seed);

// --- N3 ------------------------------------------------------------------------------------------

// N3 without a socket. Aborts on what the real one does not take.
class FakeN3 final : public IN3Port {
 public:
  struct Sent {
    UeKey ue;
    PduSessionId session;
    Qfi qfi;
    Bytes sdu;
    uint32_t teid;  // of the tunnel at that time
  };

  explicit FakeN3(IN3Sink& sink);
  ~FakeN3() override;
  FakeN3(const FakeN3&) = delete;
  FakeN3& operator=(const FakeN3&) = delete;

  // From the UPF; receive() finds it later.
  void deliver(UeKey ue, PduSessionId session, Qfi qfi, BufferPtr sdu);

  bool add_tunnel(UeKey ue, PduSessionId session, const GtpTunnel& ul,
                  uint32_t dl_teid) noexcept override;
  void remove_tunnel(UeKey ue, PduSessionId session) noexcept override;
  size_t receive(std::span<GtpRxItem> out) noexcept override;
  void send(std::span<const GtpTxItem> items) noexcept override;
  void tick(uint64_t now_us) noexcept override;
  int fd() const noexcept override { return ready_->fd(); }

  bool has_tunnel(UeKey ue, PduSessionId session) const;

  std::vector<Sent> sent;
  std::vector<size_t> batches;  // items of each send()
  std::vector<uint64_t> ticks;
  size_t no_tunnel = 0;  // UL packets without one
  size_t max_tunnels = 512;
  std::function<void()> when_sent;  // in send()
  IN3Sink& sink;
  std::deque<GtpRxItem> arrived;

 private:
  struct Tunnel {
    UeKey ue;
    GtpTunnel ul;
  };
  // N3 has one tunnel for an index and a session, whatever the generation.
  std::map<std::pair<UeIndex, PduSessionId>, Tunnel> tunnels_;
  std::unique_ptr<FdNotifier> ready_;
};

// --- PDCP ----------------------------------------------------------------------------------------

// PDCP that does what the test wants and writes down what it is told.
class FakePdcp final : public IDrbPdcpFactory {
 public:
  struct Entity;

  class Tx final : public IPdcpTx {
   public:
    explicit Tx(Entity& entity) : entity_(entity) {}
    void on_sdu(BufferPtr sdu, uint32_t arrival_us) noexcept override;
    size_t pump(uint32_t budget_bytes) noexcept override;
    bool work_left() const noexcept override;
    void on_status(const RlcStatus& status) noexcept override;
    void reconfigure(const PdcpConfig& config) noexcept override;
    void reestablish(uint16_t epoch, const SecurityConfig& security) noexcept override;
    uint16_t active_epoch() const noexcept override;

   private:
    Entity& entity_;
  };
  class Rx final : public IPdcpRx {
   public:
    explicit Rx(Entity& entity) : entity_(entity) {}
    void on_sdu(const RlcRxSdu& sdu) noexcept override;
    void tick(uint64_t now_us) noexcept override;
    void reconfigure(const PdcpConfig& config) noexcept override;
    void reestablish(uint16_t epoch, const SecurityConfig& security) noexcept override;
    uint16_t active_epoch() const noexcept override;

   private:
    Entity& entity_;
  };

  struct Entity {
    Entity(FakePdcp& pdcp, const BearerId& opened_as, IDrbSink& to)
        : factory(pdcp), bearer(opened_as), sink(to) {}
    Entity(const Entity&) = delete;
    Entity& operator=(const Entity&) = delete;
    ~Entity() = default;

    // The sink gets an SDU, with the UL SDAP header of the flow in front.
    void deliver(const Bytes& sdu, uint32_t count, Qfi qfi = kQfi);

    FakePdcp& factory;
    const BearerId bearer;
    IDrbSink& sink;
    Tx tx{*this};
    Rx rx{*this};

    PdcpConfig config{}, rx_config{};
    std::vector<uint16_t> tx_epochs, rx_epochs;  // of reestablish()
    std::vector<SecurityConfig> tx_keys, rx_keys;
    uint16_t tx_active = bearer.epoch, rx_active = bearer.epoch;
    std::vector<Bytes> dl;           // SDUs
    std::vector<uint32_t> arrivals;  // of dl
    std::vector<uint32_t> budgets;   // of pump()
    std::vector<RlcStatus> statuses;
    std::vector<RlcRxSdu> received;  // without their buffers
    std::vector<uint64_t> ticks;
    size_t backlog = 0;  // bytes that pump() can write
    size_t put_off = 0;  // calls of pump() that do something else first
    bool work_left = false;
    size_t sdu_bytes = 1;  // pump() writes only multiples of it
    std::function<void(Entity&)> when_ticked, when_received, when_closed, when_put_off;
  };

  explicit FakePdcp(DlSduRing& dl_sdu) : ring(dl_sdu) {}

  DrbPdcp open(const BearerId& bearer, const PdcpConfig& config, const SecurityConfig& security,
               IDrbSink& sink) noexcept override;
  void close(const DrbPdcp& drb) noexcept override;

  Entity& entity(UeKey ue, DrbId drb);
  bool has(UeKey ue, DrbId drb) const;

  DlSduRing& ring;
  std::vector<std::unique_ptr<Entity>> entities;
  std::vector<std::pair<UeKey, DrbId>> pumped;  // the order of the calls that wrote something
  Pool blocks{256, 40'000};                     // for deliver()
};

// --- ran-up --------------------------------------------------------------------------------------

// ran-up between its rings, with N3 and PDCP as above. All turns run under rt_guard.
class Loop {
 public:
  explicit Loop(const UpLimits& limits = {});

  void write(const UpCommand& command);
  void write(const RlcStatus& status);
  void write(const RlcRxSdu& sdu);
  bool turn();
  // Turns until there is nothing to do; returns their number.
  size_t run();
  void advance_us(uint64_t us);  // and run()
  std::vector<UpEvent> events();
  std::vector<UpEvent> events(UpEvent::Type type);  // reads all, returns those of the type

  static BearerId bearer(UeKey ue, DrbId drb, uint16_t epoch) {
    return {.ue = ue, .lcid = drb_lcid(drb), .epoch = epoch};
  }
  void barrier(UeKey ue, DrbId drb, uint16_t epoch, bool ul, bool dl);

  Time time;
  std::unique_ptr<fakes::Rings> rings = std::make_unique<fakes::Rings>();
  std::unique_ptr<FdNotifier> wake, ran_cp;
  UpEvents out;
  FakeN3 n3;
  FakePdcp pdcp;
  std::unique_ptr<ISdap> sdap = make_sdap();
  std::unique_ptr<RanUp> up;

 private:
  uint32_t seq_ = 0;
};

}  // namespace gstack::ran::test
