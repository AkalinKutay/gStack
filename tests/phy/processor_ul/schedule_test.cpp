// The time table of docs/phy.md 5.4 against its text: T(k*) - 180 us, 75 us less for the plan,
// RM_i, the earliest start of the next slot (samples at once) and the calendar (samples 150 us
// late).

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include "common/rt/thread_plan.h"
#include "phy/processor/ul_schedule.h"
#include "phy/processor/ul_workers.h"
#include "phy/uplink/pusch_grant.h"
#include "tests/phy/backend/messages_from_vectors.h"
#include "tests/phy/pusch/pusch_pdus.h"

namespace gstack::phy {
namespace {

using Windows = std::vector<std::pair<double, double>>;  // us

template <size_t N>
Windows in_us(const StaticVector<BusyWindow, N>& windows) {
  Windows result;
  for (const BusyWindow& window : windows) {
    result.emplace_back(static_cast<double>(window.begin_ns) / 1'000,
                        static_cast<double>(window.end_ns) / 1'000);
  }
  return result;
}

void expect_near(const Windows& windows, const Windows& expected) {
  ASSERT_EQ(windows.size(), expected.size());
  for (size_t i = 0; i < windows.size(); ++i) {
    EXPECT_NEAR(windows[i].first, expected[i].first, 0.1) << "window " << i;
    EXPECT_NEAR(windows[i].second, expected[i].second, 0.1) << "window " << i;
  }
}

class Schedule {
 public:
  explicit Schedule(uint16_t n_rb)
      : Schedule(backend::make_cell({.n_rb = n_rb, .offset_to_carrier = 5})) {}
  explicit Schedule(const ConfigRequest& cell)
      : cell_(std::make_unique<CellContext>(cell)),
        clock_(SlotClock::Mode::stepped, cell_->config.sample_rate_hz, cell_->slot_samples, 0),
        schedule_(clock_) {
    clock_.observe(SampleTime{28} * cell_->slot_samples);
    schedule_.configure(*cell_);
  }
  const UlSchedule& operator*() const { return schedule_; }
  const UlSchedule* operator->() const { return &schedule_; }

  // The largest TB of the band, 256QAM.
  PuschPdu full_pusch(bool new_data) const {
    PuschPdu pdu = test::make_pdu({.n_rb = cell_->config.carrier_n_rb,
                                   .qam_order = 8,
                                   .code_rate_x10240 = 9'480,
                                   .carrier_n_rb = cell_->config.carrier_n_rb});
    pdu.new_data = new_data;
    return pdu;
  }
  PuschGrant grant_of(const PuschPdu& pdu) const {
    const PuschCell& cell = cell_->config.carrier_n_rb == 51 ? test::kCell : test::kCell40;
    PuschGrant grant;
    EXPECT_TRUE(make_pusch_grant(cell, 8, pdu, grant));
    return grant;
  }

 private:
  std::unique_ptr<CellContext> cell_;
  SlotClock clock_;
  UlSchedule schedule_;
};

constexpr double kSlot29 = 14'500;  // us

TEST(UlSchedule, LeavesTimeForTheReportAndThePlan) {
  const Schedule schedule(106);
  EXPECT_EQ(schedule->start_ns(slot_point(29)), 14'500'000);
  EXPECT_EQ(schedule->deadline_ns(slot_point(33)), 33 * 500'000 - 180'000);
  EXPECT_EQ(schedule->plan_deadline_ns(slot_point(33)), 33 * 500'000 - 255'000);
}

// docs/phy.md 5.4: 60 us for the first transmission of the whole band and 27 us for the others at
// 40 MHz; the formula for the band of 20 MHz.
TEST(UlSchedule, RateRecoveryTakesTheTimeOfTheDocument) {
  const Schedule wide(106);
  for (const auto& [new_data, us] : {std::pair{true, 60.2}, std::pair{false, 26.4}}) {
    const PuschPdu pdu = wide.full_pusch(new_data);
    const PuschGrant grant = wide.grant_of(pdu);
    ASSERT_EQ(grant.g_bits, 122'112U);
    ASSERT_EQ(grant.segmentation.n_blocks, 14);
    EXPECT_NEAR(static_cast<double>(UlSchedule::rate_recovery_ns(pdu, grant)) / 1'000, us, 0.1);
  }
  const Schedule narrow(51);
  const PuschPdu pdu = narrow.full_pusch(false);
  // (500 + 0.45 * 58752) / 2100
  EXPECT_NEAR(static_cast<double>(UlSchedule::rate_recovery_ns(pdu, narrow.grant_of(pdu))) / 1'000,
              12.83, 0.01);
}

struct Case {
  uint16_t n_rb;
  double ofdm, pusch, prach;  // us
};

class UlScheduleOfNextSlot : public testing::TestWithParam<Case> {};
INSTANTIATE_TEST_SUITE_P(Bands, UlScheduleOfNextSlot,
                         testing::Values(Case{51, 5, 40, 75}, Case{106, 10, 80, 150}),
                         [](const auto& test) { return std::to_string(test.param.n_rb) + "rb"; });

TEST_P(UlScheduleOfNextSlot, FollowsFromItsRequest) {
  const Case& c = GetParam();
  const Schedule schedule(c.n_rb);
  UlTtiRequest request{};
  request.slot = slot_point(29);
  request.pucch.resize(5);
  PuschPdu pdu = schedule.full_pusch(false);
  const PuschGrant grant = schedule.grant_of(pdu);
  const double recovery = static_cast<double>(UlSchedule::rate_recovery_ns(pdu, grant)) / 1'000;
  pdu.uci.harq_bits = 1;
  request.pusch.push_back(pdu);
  pdu.uci.harq_bits = 0;
  request.pusch.push_back(pdu);
  request.prach.resize(1);
  // Only one of the two PUSCHs is valid.
  const std::array<GrantedPusch, 1> valid{{{.pdu = &request.pusch[1], .grant = &grant}}};
  const ComingSlot coming{.request = &request, .puschs = valid};
  const double front_end = 6 * 10 + c.pusch;

  EXPECT_NEAR(static_cast<double>(schedule->earliest_ready_ns(coming)) / 1'000,
              kSlot29 + 500 + c.ofdm + 37 + front_end, 0.01);

  const double latest = kSlot29 + 500 + 150 + c.ofdm + 37;
  UlBusyWindows windows = schedule->busy_windows(&coming, 0);
  expect_near(in_us(windows.l1_ul), {{latest, latest + front_end + recovery}});
  Windows expected;
  for (size_t l = 1; l <= kSymbolsPerSlot; ++l) {
    // The first symbol is 0.52 us longer than the others.
    const double end = kSlot29 + 150 + 0.52 + static_cast<double>(l) * (500 - 0.52) / 14;
    expected.emplace_back(end, end + c.ofdm);
  }
  expected.emplace_back(latest, latest + c.prach);
  expect_near(in_us(windows.l1_rx), expected);

  // The PRACH of the slot before has begun when its samples were complete.
  windows = schedule->busy_windows(&coming, 14'510'000);
  Windows with_prach{{14'510, 14'510 + c.prach}};
  for (const auto& window : expected) {
    with_prach.push_back(window);
  }
  expected.swap(with_prach);
  expect_near(in_us(windows.l1_rx), expected);
  // Samples that come late, so that symbols of this slot are there before.
  windows = schedule->busy_windows(&coming, 14'710'000);
  EXPECT_TRUE(std::ranges::is_sorted(windows.l1_rx, {}, &BusyWindow::begin_ns));
  EXPECT_EQ(windows.l1_rx.size(), expected.size());
  windows = schedule->busy_windows(nullptr, 14'510'000);
  expect_near(in_us(windows.l1_rx), {{14'510, 14'510 + c.prach}});
  EXPECT_TRUE(windows.l1_ul.empty());
  windows = schedule->busy_windows(nullptr, 0);
  EXPECT_TRUE(windows.l1_rx.empty());

  // Without PRACH and PUSCH.
  request.prach.clear();
  request.pusch.clear();
  const ComingSlot light{.request = &request, .puschs = {}};
  windows = schedule->busy_windows(&light, 0);
  EXPECT_EQ(windows.l1_rx.size(), kSymbolsPerSlot);
  expect_near(in_us(windows.l1_ul), {{latest, latest + 50}});
}

TEST(UlSchedule, KnowsTheUplinkOfASpecialSlot) {
  const Schedule schedule(51);
  UlTtiRequest request{};
  request.slot = slot_point(27);
  const ComingSlot coming{.request = &request, .puschs = {}};
  EXPECT_EQ(schedule->busy_windows(&coming, 0).l1_rx.size(), 4U);
}

// docs/phy.md 1.2: 20 MHz with the FFT of 1024 at 30.72 MS/s. The budgets of half the size are for
// 768 points only.
TEST(UlSchedule, KnowsTheLargerFftOf20Mhz) {
  ConfigRequest cell = backend::make_cell({.n_rb = 51, .offset_to_carrier = 5});
  cell.fft_size = 1'024;
  cell.sample_rate_hz = 30'720'000;
  const Schedule schedule(cell);
  UlTtiRequest request{};
  request.slot = slot_point(29);
  const ComingSlot coming{.request = &request, .puschs = {}};
  EXPECT_NEAR(static_cast<double>(schedule->earliest_ready_ns(coming)) / 1'000,
              kSlot29 + 500 + 10 + 37, 0.01);
}

// --- The workers of the thread plan --------------------------------------------------------------

// configs/host/i7-1355u.yaml, docs/platform.md 2.4: CPU 0 is shared with l1-ul, CPU 6 with l1-rx.
TEST(UlWorkers, FollowFromTheThreadPlan) {
  const Result<rt::ThreadPlan> plan =
      rt::load_plan(GSTACK_CONFIGS_DIR "/host/i7-1355u.yaml", rt::Realtime::strict,
                    rt::L1Backend::cpu, {.arch = "x86_64", .cpus = 12});
  ASSERT_TRUE(plan) << plan.error().message;
  const std::vector<UlWorkerSeat> seats = ul_worker_seats(plan.value());
  ASSERT_EQ(seats.size(), 5U);
  constexpr std::array<uint8_t, 5> kCpus = {0, 6, 7, 10, 11};
  for (size_t i = 0; i < seats.size(); ++i) {
    SCOPED_TRACE(testing::Message() << "worker " << i);
    EXPECT_EQ(seats[i].thread->name, "l1-worker/" + std::to_string(i));
    EXPECT_EQ(seats[i].spec.cpu, kCpus.at(i));
    EXPECT_EQ(seats[i].spec.core, i == 0 ? CoreClass::P : CoreClass::E);
    EXPECT_EQ(seats[i].spec.khz, i == 0 ? 2'100'000U : 1'500'000U);
    EXPECT_EQ(seats[i].with_l1_ul, i == 0);
    EXPECT_EQ(seats[i].with_l1_rx, i == 1);
  }
}

// realtime: off. The plan has no CPUs then, so there is nothing that a worker could share.
TEST(UlWorkers, HaveNoCpuWithoutRealtime) {
  const Result<rt::ThreadPlan> plan =
      rt::load_plan(GSTACK_CONFIGS_DIR "/host/i7-1355u.yaml", rt::Realtime::off, rt::L1Backend::cpu,
                    {.arch = "x86_64", .cpus = 4});
  ASSERT_TRUE(plan) << plan.error().message;
  const std::vector<UlWorkerSeat> seats = ul_worker_seats(plan.value());
  ASSERT_EQ(seats.size(), 5U);
  for (const UlWorkerSeat& seat : seats) {
    EXPECT_FALSE(seat.with_l1_ul || seat.with_l1_rx);
    EXPECT_EQ(seat.spec.khz, 2'100'000U);
  }
}

}  // namespace
}  // namespace gstack::phy
