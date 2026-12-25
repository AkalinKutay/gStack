// ran-up with the real PDCP and SDAP between a ran-cp, a ran-slot with UEs and a UPF that do what
// ran-protocols.md 9.5 says, in random order. An auditor, written from the tables of 9.5 and not
// from ran-up, decides which messages ran-up has to take.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <deque>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

#include "common/metrics/metrics.h"
#include "common/rt/guard.h"
#include "tests/ran/up/sim.h"
#include "tests/ran/up/support.h"

namespace gstack::ran {
namespace {

using namespace test;
using fakes::newer_epoch;

// Stands between ran-up and its PDCP.
//   Order of a ring: ran-slot writes the data of an epoch behind the barrier of that epoch, so the
//   place of a message in its ring alone tells whether it is of the epoch that is active when
//   ran-up reads it. Those and no others go to PDCP, in this order.
//   A barrier counts if ran-cp has written the ReestablishDrb of its epoch.
//   The sender writes nothing from the command to the barrier, nor, with status reports, until the
//   receiver is past the barrier as well.
//   Applied comes once both directions are past the barrier.
class Auditor final : public Witness, public IDrbPdcpFactory {
 public:
  explicit Auditor(IDrbPdcpFactory& real) : real_(real) {}

  // --- What was written
  // ----------------------------------------------------------------------------

  void commanded(const UpCommand& command) override {
    if (command.type == UpCommand::Type::AddDrb) {
      auto life = std::make_unique<Life>();
      life->first = command.drb_config.epoch;
      life->reports = command.drb_config.pdcp.status_report_required;
      life->active = life->passed = {life->first, life->first};
      life->told = life->applied = life->first;
      lives_[{command.ue.index, command.ue.generation, command.drb}].push_back(std::move(life));
    } else if (command.type == UpCommand::Type::ReestablishDrb) {
      lives_.at({command.ue.index, command.ue.generation, command.drb})
          .back()
          ->commands.push_back(command.reestablish.epoch);
    }
  }
  void written(const BearerId& bearer, bool ul, bool barrier, uint64_t id) override {
    Life& life = life_of(bearer);
    uint16_t& active = life.active[ul ? 1 : 0];
    const bool counts = barrier ? contains(life.commands, bearer.epoch) && bearer.epoch != active
                                : bearer.epoch == active;
    ASSERT_TRUE(counts || !barrier) << "the simulation itself breaks 9.5";
    if (counts) {
      active = bearer.epoch;
      life.expected[ul ? 1 : 0].emplace_back(id, barrier);
      ++messages;
    }
  }
  void applied(const UpEvent& event) override {
    Life& life = life_of({.ue = event.ue, .lcid = drb_lcid(event.drb), .epoch = event.epoch});
    EXPECT_TRUE(contains(life.commands, event.epoch));
    EXPECT_TRUE(newer_epoch(event.epoch, life.applied)) << "Applied twice";
    for (const uint16_t passed : life.passed) {
      EXPECT_FALSE(newer_epoch(event.epoch, passed)) << "Applied before the barrier";
    }
    life.applied = event.epoch;
  }

  // Nothing is on its way any more.
  void expect_complete() const {
    for (const auto& [key, lives] : lives_) {
      for (const auto& life : lives) {
        if (!life->open) {
          continue;
        }
        EXPECT_TRUE(life->expected[0].empty()) << "statuses were dropped";
        EXPECT_TRUE(life->expected[1].empty()) << "SDUs were dropped";
        if (!life->commands.empty()) {
          EXPECT_EQ(life->applied, life->commands.back());
        }
      }
    }
  }

  // --- What ran-up does
  // ----------------------------------------------------------------------------

  DrbPdcp open(const BearerId& bearer, const PdcpConfig& config, const SecurityConfig& security,
               IDrbSink& sink) noexcept override {
    const DrbPdcp pdcp = real_.open(bearer, config, security, sink);
    const rt::RtExemption exempt;
    if (pdcp.tx == nullptr) {
      return pdcp;
    }
    Life& life = life_of(bearer);
    EXPECT_FALSE(life.open);
    life.open = true;
    drbs_.push_back(std::make_unique<AuditedDrb>(life, pdcp));
    return {.tx = &drbs_.back()->tx, .rx = &drbs_.back()->rx};
  }
  void close(const DrbPdcp& drb) noexcept override {
    DrbPdcp real{};
    {
      const rt::RtExemption exempt;
      const auto it = std::find_if(drbs_.begin(), drbs_.end(),
                                   [&](const auto& other) { return &other->tx == drb.tx; });
      GSTACK_ASSERT(it != drbs_.end());
      real = (*it)->real;
      (*it)->life.open = false;
      drbs_.erase(it);
    }
    real_.close(real);
  }

  size_t messages = 0;

 private:
  using Key = std::tuple<UeIndex, uint16_t, DrbId>;
  struct Life {  // of a DRB, from AddDrb on
    uint16_t first = 0;
    bool reports = false, open = false;
    std::vector<uint16_t> commands;                                 // epochs of ReestablishDrb
    std::array<uint16_t, 2> active{}, passed{};                     // written, read: DL, UL
    std::array<std::deque<std::pair<uint64_t, bool>>, 2> expected;  // message, barrier
    uint16_t told = 0;  // of the last command that ran-up has read
    uint16_t applied = 0;

    bool may_send() const {
      return !newer_epoch(told, passed[0]) && (!reports || passed[0] == passed[1]);
    }
    void take(bool ul, bool barrier, uint16_t epoch, uint64_t id) {
      const rt::RtExemption exempt;
      auto& queue = expected[ul ? 1 : 0];
      GSTACK_ASSERT(!queue.empty() && queue.front() == std::pair(id, barrier) &&
                    "ran-up takes a message that it must not take, or has dropped the one before");
      queue.pop_front();
      if (barrier) {
        passed[ul ? 1 : 0] = epoch;
      }
    }
  };
  struct AuditedDrb {
    struct Tx final : public IPdcpTx {
      Tx(Life& of, IPdcpTx& to) : life(of), real(to) {}
      void on_sdu(BufferPtr sdu, uint32_t us) noexcept override { real.on_sdu(std::move(sdu), us); }
      size_t pump(uint32_t budget) noexcept override {
        const size_t written = real.pump(budget);
        GSTACK_ASSERT((written == 0 || life.may_send()) && "DL data between command and barrier");
        return written;
      }
      bool work_left() const noexcept override { return real.work_left(); }
      void on_status(const RlcStatus& status) noexcept override {
        life.take(false, status.type == RlcStatus::Type::Barrier, status.bearer.epoch,
                  message_id(status));
        real.on_status(status);
      }
      void reconfigure(const PdcpConfig& config) noexcept override { real.reconfigure(config); }
      void reestablish(uint16_t epoch, const SecurityConfig& keys) noexcept override {
        life.told = epoch;
        real.reestablish(epoch, keys);
      }
      uint16_t active_epoch() const noexcept override { return real.active_epoch(); }
      Life& life;
      IPdcpTx& real;
    };
    struct Rx final : public IPdcpRx {
      Rx(Life& of, IPdcpRx& to) : life(of), real(to) {}
      void on_sdu(const RlcRxSdu& sdu) noexcept override {
        life.take(true, sdu.barrier, sdu.bearer.epoch, message_id(sdu));
        real.on_sdu(sdu);
      }
      void tick(uint64_t now_us) noexcept override { real.tick(now_us); }
      void reconfigure(const PdcpConfig& config) noexcept override { real.reconfigure(config); }
      void reestablish(uint16_t epoch, const SecurityConfig& keys) noexcept override {
        real.reestablish(epoch, keys);
      }
      uint16_t active_epoch() const noexcept override { return real.active_epoch(); }
      Life& life;
      IPdcpRx& real;
    };
    AuditedDrb(Life& of, const DrbPdcp& pdcp)
        : life(of), real(pdcp), tx(of, *pdcp.tx), rx(of, *pdcp.rx) {}
    Life& life;
    DrbPdcp real;
    Tx tx;
    Rx rx;
  };

  static bool contains(const std::vector<uint16_t>& epochs, uint16_t epoch) {
    return std::find(epochs.begin(), epochs.end(), epoch) != epochs.end();
  }
  // An identity may come back after a change of the key.
  Life& life_of(const BearerId& bearer) {
    auto& lives = lives_.at(
        {bearer.ue.index, bearer.ue.generation, static_cast<DrbId>(bearer.lcid - drb_lcid(0))});
    const auto it = std::find_if(lives.rbegin(), lives.rend(), [&](const auto& life) {
      return !newer_epoch(life->first, bearer.epoch);
    });
    GSTACK_ASSERT(it != lives.rend());
    return **it;
  }

  IDrbPdcpFactory& real_;
  std::map<Key, std::vector<std::unique_ptr<Life>>> lives_;
  std::vector<std::unique_ptr<AuditedDrb>> drbs_;
};

// In AM nothing is lost, so t-Reordering must not give anything up while ran-up or the DL of a UE
// stands still; in UM it is 40 ms.
constexpr SimEvents kPatient{.t_reordering_ms = 3000};

// The UEs send more than a radio could carry, to find mistakes sooner. All of it goes to N3; what
// the limits of the queue do is tested elsewhere (parts_test, load_test).
constexpr UpLimits kNoLimits{.uplink = {.transport_blocks = 1'000'000,
                                        .small_blocks = 1'000'000,
                                        .large_blocks = 1'000'000,
                                        .packets_per_ms = 1'000'000}};

struct Shape {
  uint32_t steps = 8000;
  size_t ues = 3;
  uint32_t up_turns = 8;  // of 16 steps
  uint32_t pause = 0;     // steps without ran-up, now and then
  SimEvents events = kPatient;
  SimSlot::Options slot;
  uint32_t dl_packets = 6;  // at a time for a flow
  UpLimits limits = kNoLimits;
};

class World {
 public:
  World(uint32_t seed, const Shape& shape)
      : shape_(shape),
        random_(seed),
        wake_(std::move(FdNotifier::create()).value()),
        ran_cp_(std::move(FdNotifier::create()).value()),
        events_(rings_->up_evt, *ran_cp_),
        n3_(events_),
        real_pdcp_(make_drb_pdcp_factory(
            PdcpSide::Gnb,
            {.out = rings_->dl_sdu, .packets = *packets_, .large_packets = *large_})),
        auditor_(*real_pdcp_),
        up_(std::move(RanUp::create({.pdcp = auditor_,
                                     .sdap = *sdap_,
                                     .n3 = n3_,
                                     .events = events_,
                                     .up_cmd = rings_->up_cmd,
                                     .ul_sdu = rings_->ul_sdu,
                                     .rlc_status = rings_->rlc_status,
                                     .dl_sdu = rings_->dl_sdu,
                                     .wake = *wake_,
                                     .clock = time_.clock()},
                                    shape.limits))
                .value()),
        cp_(*rings_, *sim_, *wake_, seed + 1, shape.ues, shape.events, &auditor_),
        slot_(*rings_, *sim_, *wake_, seed + 2, shape.slot, &auditor_),
        upf_(*sim_) {}

  void run() {
    for (uint32_t i = 0; i < shape_.steps; ++i) {
      step(true, true);
    }
    // No new procedure, but data: every DRB that is left has to carry some.
    for (int i = 0; i < 600; ++i) {
      step(false, true);
    }
    for (int i = 0; i < 4000 || !(cp_.idle() && slot_.idle()); ++i) {
      ASSERT_LT(i, 100'000) << "a procedure does not end";
      step(false, false);
    }
    check();
  }

  std::map<std::string, size_t>& count() { return cp_.count; }
  size_t retried() const { return slot_.retried(); }
  uint64_t refused() const { return refused_.value() - refused_before_; }  // by the queue for N3
  uint64_t given_up() const { return given_up_.value() - given_up_before_; }
  size_t messages() const { return auditor_.messages; }

 private:
  void step(bool procedures, bool data) {
    const uint32_t choice = below(16);
    if (shape_.pause != 0 && below(500) == 0) {
      paused_ = shape_.pause;
    }
    paused_ -= std::min(paused_, 1U);
    if (choice < shape_.up_turns) {
      if (paused_ == 0) {
        turn();
      }
    } else if (choice < shape_.up_turns + 2) {
      cp_.step(procedures);
    } else if (choice < shape_.up_turns + 3) {
      upf_.take_commands();
      if (data) {
        send_dl();
      }
    } else {
      time_.advance_us(500);
      slot_.step(time_.now_us(), data);
    }
  }

  uint32_t below(uint32_t n) { return static_cast<uint32_t>(random_() % n); }

  void turn() {
    {
      const rt::RtScope scope;
      up_->run_once();
    }
    for (const FakeN3::Sent& sent : n3_.sent) {
      upf_.receive(sent.sdu);
    }
    n3_.sent.clear();
  }

  void send_dl() {
    for (auto& [id, flow] : upf_.flows()) {
      for (uint32_t i = below(shape_.dl_packets + 1); flow.on && i > 0; --i) {
        const Bytes sdu = numbered(id, flow.next++);
        n3_.deliver(flow.ue, flow.session, flow.qfi,
                    (sdu.size() > 2160 ? large_ : packets_).buffer(sdu, 128));
      }
    }
  }

  static bool goes_up(const std::vector<uint32_t>& numbers) {
    return std::adjacent_find(numbers.begin(), numbers.end(),
                              [](uint32_t a, uint32_t b) { return a >= b; }) == numbers.end();
  }
  static bool has_no_gap(const std::vector<uint32_t>& numbers) {
    return goes_up(numbers) &&
           (numbers.empty() || numbers.back() - numbers.front() + 1 == numbers.size());
  }

  void check() {
    auditor_.expect_complete();
    EXPECT_EQ(n3_.no_tunnel, 0U);
    size_t dl_sdus = 0, ul_sdus = 0, ul_missing = 0;
    for (const auto& record : slot_.records()) {
      SCOPED_TRACE(testing::Message() << "ue " << static_cast<int>(record->ue.index) << " drb "
                                      << static_cast<int>(record->drb) << " am " << record->rlc_am
                                      << " open " << record->open);
      for (const auto& [flow, numbers] : record->dl) {
        dl_sdus += numbers.size();
        const bool own = flow == dl_flow(record->ue, record->qfi);
        if (record->rlc_am && own) {
          EXPECT_TRUE(has_no_gap(numbers)) << "DL SDUs were lost or came twice";
        } else {
          EXPECT_TRUE(goes_up(numbers)) << "DL SDUs came twice or in the wrong order";
        }
      }
      if (record->rlc_am && record->open) {
        const uint32_t flow = dl_flow(record->ue, record->qfi);
        EXPECT_TRUE(record->dl.contains(flow));
        EXPECT_EQ(record->dl[flow].empty() ? 0 : record->dl[flow].back() + 1,
                  upf_.flows().at(flow).next);
      }
      const std::vector<uint32_t>& ul = upf_.ul[record->ul_flow];
      ul_sdus += ul.size();
      EXPECT_TRUE(goes_up(ul)) << "UL SDUs came twice or in the wrong order";
      if (record->rlc_am && record->open) {
        ul_missing += record->ul_sent - ul.size();
      }
    }
    // Without a buffer for what is behind a gap PDCP does not wait for the missing SDU, which it
    // then drops as a late one (ran-protocols.md 4.3).
    const uint64_t late = given_up() == 0 ? 0 : late_.value() - late_before_;
    EXPECT_LE(ul_missing, late + refused()) << "UL SDUs were lost";
    cp_.count["DL SDU"] = dl_sdus;
    cp_.count["UL SDU"] = ul_sdus;
  }

  const Shape shape_;
  std::mt19937 random_;
  metrics::Counter& given_up_ = metrics::counter("pdcp_rx_gap_given_up");
  metrics::Counter& late_ = metrics::counter("pdcp_rx_dropped", "duplicate");
  metrics::Counter& refused_ = metrics::counter("up_dropped", "n3_queue");
  const uint64_t given_up_before_ = given_up_.value(), late_before_ = late_.value(),
                 refused_before_ = refused_.value();
  uint32_t paused_ = 0;
  Time time_;
  std::unique_ptr<fakes::Rings> rings_ = std::make_unique<fakes::Rings>();
  std::unique_ptr<SimRings> sim_ = std::make_unique<SimRings>();
  std::unique_ptr<FdNotifier> wake_, ran_cp_;
  Pool packets_{2304, 16384}, large_{9344, 512};
  UpEvents events_;
  FakeN3 n3_;
  std::unique_ptr<ISdap> sdap_ = make_sdap();
  std::unique_ptr<IDrbPdcpFactory> real_pdcp_;
  Auditor auditor_;
  std::unique_ptr<RanUp> up_;
  SimCp cp_;
  SimSlot slot_;
  SimUpf upf_;
};

class Handshake : public testing::TestWithParam<uint32_t> {};

#if defined(__SANITIZE_THREAD__)  // 50 times slower, and all of this is one thread
constexpr uint32_t kLoadedSteps = 1000;
#else
constexpr uint32_t kLoadedSteps = 3000;
#endif

TEST_P(Handshake, EveryMessageIsJudgedAsTheTablesSayAndNothingIsLost) {
  World world(GetParam(), {});
  world.run();
  // The run has seen what it is for.
  for (const char* const what : {"add UE", "add DRB", "remove DRB", "refresh", "reestablish"}) {
    EXPECT_GT(world.count()[what], 3U) << what;
  }
  EXPECT_EQ(world.given_up(), 0U);
  EXPECT_EQ(world.refused(), 0U);
  EXPECT_GT(world.count()["DL SDU"], 1000U);
  EXPECT_GT(world.count()["UL SDU"], 1000U);
}

// ran-up is away for long: ran-slot finds its rings full and keeps data and barriers back.
TEST_P(Handshake, HoldsWithFullRings) {
  Shape shape{.steps = kLoadedSteps,
              .ues = 6,
              .up_turns = 6,
              .pause = 300,
              .events = kPatient,
              .slot = {},
              .dl_packets = 2};
  shape.slot = {.dl_sdus = 40, .ul_sdus = 60, .ul_new = 60};
  shape.events.remove_ue = 0;
  World world(GetParam() + 1000, shape);
  world.run();
  EXPECT_GT(world.retried(), 0U);
}

TEST_P(Handshake, HoldsWhileTheQueueForN3RefusesPackets) {
  Shape shape{.steps = kLoadedSteps, .ues = 6, .events = kPatient, .slot = {}, .limits = {}};
  shape.slot = {.dl_sdus = 12, .ul_sdus = 30, .ul_new = 20};
  World world(GetParam() + 2000, shape);
  world.run();
  EXPECT_GT(world.refused(), 0U);
}

#if defined(__SANITIZE_THREAD__)
constexpr uint32_t kSeeds = 1;
#elif defined(__SANITIZE_ADDRESS__)
constexpr uint32_t kSeeds = 4;
#else
constexpr uint32_t kSeeds = 12;
#endif
INSTANTIATE_TEST_SUITE_P(Seeds, Handshake, testing::Range(1U, 1U + kSeeds));

}  // namespace
}  // namespace gstack::ran
