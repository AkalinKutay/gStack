// l1-rx, docs/phy.md 6.1 and 6.4: samples and requests in, jobs for l1-ul out. The test takes the
// place of l1-ul and of the threads around it.

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <ostream>
#include <random>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "common/metrics/metrics.h"
#include "common/rt/guard.h"
#include "phy/processor/ul_intake.h"
#include "tests/common/rt_guard/require.h"
#include "tests/phy/backend/messages_from_vectors.h"
#include "tests/phy/backend/signal.h"
#include "tests/phy/processor_ul/uplink_rig.h"
#include "tests/vectors/io/vector_file.h"

namespace gstack::phy {
namespace {

using test::RigOptions;
using test::UlSurroundings;
using Control = L1Control::Type;
using Job = UlSlotJob::Type;

std::string name_of(Job type) {
  constexpr std::array<const char*, 6> kNames = {"Slot", "Late", "Config", "Start", "Stop", "Step"};
  return kNames.at(static_cast<size_t>(type));
}

// Slots 7 (special), 8 and 9 of a period have UL symbols.
class Intake : public UlSurroundings {
 public:
  explicit Intake(const ConfigRequest& cell = backend::make_cell({}),
                  const RigOptions& options = {})
      : UlSurroundings(cell, options),
        grids_(kUlGrids, ResourceGrid(cell.n_rx, cell.carrier_n_rb)),
        intake_(this->options(), ports(), rings, grids_) {
    for (uint8_t grid = 0; grid < kUlGrids; ++grid) {
      EXPECT_TRUE(rings.grid_free.try_push(grid));
    }
    set_time(20, 100);
    control(Control::Config);
    control(Control::Start);
    run();
    EXPECT_EQ(take_names(), (std::vector<std::string>{"Config", "Start"}));
  }

  ResourceGrid& grid(uint8_t i) { return grids_.at(i); }

  void run() {
    const rt::RtScope scope;
    while (intake_.serve()) {
    }
  }
  // Jobs with a grid keep it until give_back().
  std::vector<UlSlotJob> take_jobs() {
    std::vector<UlSlotJob> jobs;
    for (UlSlotJob job{}; rings.ul_job.try_pop(job);) {
      EXPECT_EQ(job.grid == kNoGrid, job.type != Job::Slot);
      jobs.push_back(job);
    }
    return jobs;
  }
  // "Slot 28+": the type, the slot and whether the next request is there; gives the grids back.
  std::vector<std::string> take_names() {
    std::vector<std::string> names;
    for (const UlSlotJob& job : take_jobs()) {
      std::string name = name_of(job.type);
      if (job.type == Job::Slot || job.type == Job::Late) {
        name += ' ' + std::to_string(slot_index(job.request.slot));
      }
      if (job.has_next) {
        EXPECT_EQ(job.next.slot, job.request.slot + 1);
        name += '+';
      }
      give_back(job);
      names.push_back(name);
    }
    return names;
  }
  void give_back(const UlSlotJob& job) {
    if (job.grid != kNoGrid) {
      ASSERT_TRUE(rings.grid_free.try_push(job.grid));
    }
  }
  // "Late 28": code and slot of the errors.
  std::vector<std::string> take_errors() {
    std::vector<std::string> errors;
    for (const PhyIndication& x : take_rx()) {
      if (x.type != PhyIndication::Type::Error) {
        ADD_FAILURE() << "not an error";
        continue;
      }
      EXPECT_EQ(x.error.message, MessageId::UlTti);
      const char* const name = x.error.code == ErrorCode::LateRequest  ? "Late "
                               : x.error.code == ErrorCode::MsgSlotErr ? "Format "
                                                                       : "Pdu ";
      errors.push_back(name + std::to_string(slot_index(x.slot)));
    }
    return errors;
  }

  // The tick at the beginning of the slot behind this one, with all of its samples.
  void end_slot(int64_t slot, uint32_t lost = 0) {
    set_time(slot + 1, 0);
    tell_slot(slot, lost);
    run();
  }

 private:
  std::vector<ResourceGrid> grids_;
  UlIntake intake_;
};

using Names = std::vector<std::string>;

// --- Samples -------------------------------------------------------------------------------------

// Two antennas of 40 MHz, in packets as from the radio.
TEST(UlIntake, DemodulatesASymbolAsSoonAsItIsComplete) {
  const ConfigRequest cell = backend::make_cell({.n_rb = 106, .n_rx = 2});
  Intake intake(cell);
  const backend::Carrier carrier = backend::carrier_of(cell);
  constexpr int64_t kSlot = 28;
  std::mt19937 random(1);
  std::uniform_int_distribution<int> value(-3'000, 3'000);
  // A signal with a CP, or the earlier window of L1 would see something else.
  std::vector<cs16> samples;
  std::vector<backend::Grid> expected;
  for (int antenna = 0; antenna < 2; ++antenna) {
    backend::Grid grid(cell.carrier_n_rb);
    for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
      for (size_t k = 0; k < grid.width(); ++k) {
        grid.at(l, k) = {value(random) / 100.0, value(random) / 100.0};
      }
    }
    for (const backend::cf64 x : backend::modulate(carrier, 8, grid)) {
      samples.push_back(
          {static_cast<int16_t>(std::lrint(x.real())), static_cast<int16_t>(std::lrint(x.imag()))});
    }
    expected.push_back(
        backend::demodulate(carrier, 8, std::span(samples).last(carrier.slot_samples())));
  }
  intake.put_samples(kSlot, samples);
  intake.write(UlSurroundings::request(kSlot));
  constexpr cf32 kUntouched{99, 99};
  for (uint8_t g = 0; g < kUlGrids; ++g) {
    for (size_t antenna = 0; antenna < 2; ++antenna) {
      for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
        std::ranges::fill(intake.grid(g).symbol(antenna, l), kUntouched);
      }
    }
  }
  // The first grid of the ring.
  const ResourceGrid& grid = intake.grid(0);
  const uint32_t packet = intake.slot_samples() / 9;
  intake.set_time(kSlot, 0);
  for (uint32_t first = 0; first < intake.slot_samples(); first += packet) {
    intake.tell(kSlot, first, packet);
    intake.run();
    const uint32_t end = first + packet;
    EXPECT_EQ(intake.rings.ul_job.size(), end == intake.slot_samples() ? 1U : 0U);
    for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
      const bool is_complete = backend::symbol_start(cell.fft_size, l) +
                                   backend::cp_length(cell.fft_size, l) + cell.fft_size <=
                               end;
      EXPECT_EQ(grid.symbol(1, l)[0] != kUntouched, is_complete) << "symbol " << l << " at " << end;
    }
  }
  double worst = 0;
  for (size_t antenna = 0; antenna < 2; ++antenna) {
    for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
      for (size_t k = 0; k < grid.n_subcarriers(); ++k) {
        const backend::cf64 is = backend::cf64(grid.symbol(antenna, l)[k]) * backend::kFullScale;
        worst = std::max(worst, std::abs(is - expected[antenna].at(l, k)));
      }
    }
  }
  // The rounding to cs16 disturbs the two windows differently: 0.4 steps, over sqrt(1536).
  EXPECT_LT(worst, 0.1);
  EXPECT_EQ(intake.take_names(), Names{"Slot 28"});
}

TEST(UlIntake, TakesOnlyTheUplinkOfASpecialSlot) {
  Intake intake;  // 4 UL symbols
  for (uint8_t g = 0; g < kUlGrids; ++g) {
    for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
      std::ranges::fill(intake.grid(g).symbol(0, l), cf32{99, 99});
    }
  }
  intake.write(UlSurroundings::request(27));
  intake.end_slot(27);
  ASSERT_EQ(intake.take_names(), Names{"Slot 27"});
  for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
    EXPECT_EQ(intake.grid(0).symbol(0, l)[5] == (cf32{99, 99}), l < 10) << "symbol " << l;
  }
}

TEST(UlIntake, CountsLostSamples) {
  Intake intake;
  const uint32_t third = intake.slot_samples() / 3;
  intake.write(UlSurroundings::request(28));
  intake.write(UlSurroundings::request(29));
  intake.set_time(28, 400);
  intake.tell(28, 0, third);
  intake.tell(28, third, third, 77);
  intake.tell(28, 2 * third, third);
  intake.run();
  std::vector<UlSlotJob> jobs = intake.take_jobs();
  ASSERT_EQ(jobs.size(), 1U);
  EXPECT_EQ(jobs[0].type, Job::Slot);
  EXPECT_EQ(jobs[0].lost_samples, 77U);
  EXPECT_TRUE(jobs[0].has_next);
  intake.give_back(jobs[0]);
  // The whole slot in one piece, as after a gap of the stream.
  intake.end_slot(29, intake.slot_samples());
  jobs = intake.take_jobs();
  ASSERT_EQ(jobs.size(), 1U);
  EXPECT_EQ(jobs[0].lost_samples, intake.slot_samples());
  EXPECT_FALSE(jobs[0].has_next);
  intake.give_back(jobs[0]);
}

// docs/phy.md 6.5: the place of a slot in rx_samples belongs to the slot 20 later as soon as that
// is on air. Its samples would give results that seem to be right, so they are lost for this one.
TEST(UlIntake, LosesSamplesThatItIsTooLateToRead) {
  Intake intake;
  const uint32_t half = intake.slot_samples() / 2;
  // The last moment.
  intake.write(UlSurroundings::request(28));
  intake.set_time(48, 0);
  intake.tell_slot(28);
  intake.run();
  std::vector<UlSlotJob> jobs = intake.take_jobs();
  ASSERT_EQ(jobs.size(), 1U);
  EXPECT_EQ(jobs[0].lost_samples, 0U);
  intake.give_back(jobs[0]);
  // Behind it.
  intake.write(UlSurroundings::request(38));
  intake.set_time(58, 1);
  intake.tell_slot(38);
  intake.run();
  jobs = intake.take_jobs();
  ASSERT_EQ(jobs.size(), 1U);
  EXPECT_EQ(jobs[0].type, Job::Slot);
  EXPECT_EQ(jobs[0].lost_samples, intake.slot_samples());
  intake.give_back(jobs[0]);
  // Only the first of three packets was read in time, and it was too late for the second one.
  const uint32_t third = intake.slot_samples() / 3;
  intake.write(UlSurroundings::request(68));
  intake.set_time(68, 200);
  intake.tell(68, 0, third);
  intake.run();
  intake.set_time(88, 1);
  intake.tell(68, third, third);
  intake.tell(68, 2 * third, third);
  intake.run();
  jobs = intake.take_jobs();
  ASSERT_EQ(jobs.size(), 1U);
  EXPECT_GT(jobs[0].lost_samples, 0U);
  intake.give_back(jobs[0]);
  // What comes in time is received again.
  intake.write(UlSurroundings::request(88));
  intake.set_time(88, 300);
  intake.tell(88, 0, half);
  intake.tell(88, half, half);
  intake.run();
  jobs = intake.take_jobs();
  ASSERT_EQ(jobs.size(), 1U);
  EXPECT_EQ(jobs[0].request.slot, slot_point(88));
  EXPECT_EQ(jobs[0].lost_samples, 0U);
  intake.give_back(jobs[0]);
}

// The time runs out while the samples are read: 14 FFTs for each of two antennas take longer than
// the 20 us that are left. If the machine stops this thread before, it is too late from the start,
// with the same result.
TEST(UlIntake, LosesSamplesThatAreOverwrittenWhileItReads) {
  Intake intake(backend::make_cell({.n_rb = 106, .n_rx = 2}), {.clock = SlotClock::Mode::realtime});
  intake.write(UlSurroundings::request(1'028));
  intake.tell_slot(1'028);
  intake.set_time(1'048, -20);
  intake.run();
  const std::vector<UlSlotJob> jobs = intake.take_jobs();
  ASSERT_EQ(jobs.size(), 1U);
  EXPECT_EQ(jobs[0].type, Job::Slot);
  EXPECT_EQ(jobs[0].lost_samples, intake.slot_samples());
}

// The contract of rx_chunk rules it out, but nothing may stay open.
TEST(UlIntake, ClosesASlotWhoseEndNeverComes) {
  Intake intake;
  const uint32_t half = intake.slot_samples() / 2;
  for (const int64_t slot : {28, 29}) {
    intake.write(UlSurroundings::request(slot));
  }
  intake.set_time(28, 300);
  intake.tell(28, 0, half);
  intake.run();
  EXPECT_TRUE(intake.take_names().empty());
  intake.set_time(38, 100);
  intake.write(UlSurroundings::request(38));
  intake.end_slot(38);
  std::vector<UlSlotJob> jobs = intake.take_jobs();
  ASSERT_EQ(jobs.size(), 3U);
  EXPECT_EQ(jobs[0].type, Job::Slot);
  EXPECT_EQ(jobs[0].lost_samples, half);
  EXPECT_EQ(jobs[1].type, Job::Late);
  EXPECT_EQ(jobs[1].request.slot, slot_point(29));
  EXPECT_EQ(jobs[2].type, Job::Slot);
  EXPECT_EQ(jobs[2].lost_samples, 0U);
}

TEST(UlIntake, IgnoresTheSlotInWhichTheCellStarts) {
  Intake intake;  // started in slot 20
  intake.control(Control::Stop);
  intake.set_time(28, 100);
  intake.control(Control::Start);
  intake.run();
  EXPECT_EQ(intake.take_names(), (Names{"Stop", "Start"}));
  const uint32_t half = intake.slot_samples() / 2;
  intake.tell(28, half, half);
  intake.run();
  EXPECT_TRUE(intake.take_names().empty());
  EXPECT_TRUE(intake.take_errors().empty());
  intake.write(UlSurroundings::request(29));
  intake.end_slot(29);
  EXPECT_EQ(intake.take_names(), Names{"Slot 29"});
}

TEST(UlIntake, WithoutAGridTheRequestIsLate) {
  Intake intake;
  const metrics::Counter& empty = metrics::counter("ul_grid_empty");
  const uint64_t before = empty.value();
  std::vector<UlSlotJob> held;
  for (const int64_t slot : {28, 38, 48, 58, 68}) {
    intake.set_time(slot - 2, 0);
    intake.write(UlSurroundings::request(slot));
    intake.end_slot(slot);
    for (const UlSlotJob& job : intake.take_jobs()) {
      held.push_back(job);
    }
  }
  ASSERT_EQ(held.size(), 5U);
  EXPECT_EQ(held[3].type, Job::Slot);
  EXPECT_EQ(held[4].type, Job::Late);
  EXPECT_EQ(empty.value(), before + 1);
  intake.give_back(held[1]);
  intake.set_time(76, 0);
  intake.write(UlSurroundings::request(78));
  intake.end_slot(78);
  const std::vector<UlSlotJob> jobs = intake.take_jobs();
  ASSERT_EQ(jobs.size(), 1U);
  EXPECT_EQ(jobs[0].grid, held[1].grid);
}

// --- Requests ------------------------------------------------------------------------------------

TEST(UlIntake, FindsTheNextRequestForThePlan) {
  Intake intake;
  // The special slot takes what is there, and still waits for what is not.
  intake.write(UlSurroundings::request(27));
  intake.write(UlSurroundings::request(28));
  intake.end_slot(27);
  EXPECT_EQ(intake.take_names(), Names{"Slot 27+"});
  intake.write(UlSurroundings::request(29));
  intake.end_slot(28);
  intake.end_slot(29);
  EXPECT_EQ(intake.take_names(), (Names{"Slot 28+", "Slot 29"}));

  intake.set_time(35, 0);
  intake.write(UlSurroundings::request(37));
  intake.end_slot(37);
  EXPECT_EQ(intake.take_names(), Names{"Slot 37"});
  intake.write(UlSurroundings::request(38));  // before its first symbol
  intake.end_slot(38);
  // Slot 38 was received, so the request for 39 had to be there at its end.
  EXPECT_EQ(intake.take_names(), Names{"Slot 38"});
  EXPECT_EQ(intake.take_errors(), Names{"Late 39"});
  intake.write(UlSurroundings::request(39));
  intake.run();
  EXPECT_EQ(intake.take_names(), Names{"Late 39"});
  intake.end_slot(39);
  EXPECT_TRUE(intake.take_names().empty());
  EXPECT_TRUE(intake.take_errors().empty()) << "one LateRequest for a slot";
}

TEST(UlIntake, LooksForTheRequestAtTheFirstSymbol) {
  Intake intake;
  const uint32_t packet = intake.slot_samples() / 9;
  // Slot 28 has no request, so that of 29 has time until its own first symbol.
  intake.end_slot(28);
  EXPECT_EQ(intake.take_errors(), Names{"Late 28"});
  intake.write(UlSurroundings::request(29));
  intake.tell(29, 0, packet);
  intake.run();
  EXPECT_TRUE(intake.take_errors().empty());
  // The first UL symbol of the special slot is number 10: in the seventh of nine packets.
  intake.set_time(37, 0);
  for (uint32_t i = 0; i < 6; ++i) {
    intake.tell(37, i * packet, packet);
  }
  intake.run();
  EXPECT_TRUE(intake.take_errors().empty());
  EXPECT_EQ(intake.take_names(), Names{"Slot 29"}) << "whose end has not come";
  intake.write(UlSurroundings::request(37));
  for (uint32_t i = 6; i < 9; ++i) {
    intake.tell(37, i * packet, packet);
  }
  intake.run();
  EXPECT_EQ(intake.take_names(), Names{"Slot 37"});
  EXPECT_TRUE(intake.take_errors().empty());
}

TEST(UlIntake, PassesOnLateRequestsInOrder) {
  Intake intake;
  intake.end_slot(28);
  intake.end_slot(29);
  EXPECT_EQ(intake.take_errors(), (Names{"Late 28", "Late 29"}));
  // Behind them one for later, which waits; the second one for slot 29 has lost its turn as well.
  for (const int64_t slot : {28, 29, 29, 31 + 6}) {
    intake.set_time(34, 0);
    intake.write(UlSurroundings::request(slot));
  }
  intake.run();
  EXPECT_EQ(intake.take_names(), (Names{"Late 28", "Late 29", "Late 29"}));
  intake.end_slot(37);
  EXPECT_EQ(intake.take_names(), Names{"Slot 37"});
  EXPECT_TRUE(intake.take_errors().empty());
}

// docs/phy.md 6.4: MsgSlotErr, and the PDUs are closed as those of a late request. There is no
// LateRequest besides.
TEST(UlIntake, RefusesMalformedRequests) {
  const auto with_pusch = [](int64_t slot) {
    UlTtiRequest request = UlSurroundings::request(slot);
    request.pusch.push_back(PuschPdu{});
    return request;
  };
  // Writes a length that no caller of StaticVector can.
  const auto set_size = [](auto& list, uint32_t size) {
    std::memcpy(reinterpret_cast<std::byte*>(&list) + sizeof(list) - sizeof(size), &size,
                sizeof(size));
    ASSERT_EQ(list.size(), size);
  };
  {
    SCOPED_TRACE("the due tick is too early");
    Intake intake;
    UlTtiRequest request = with_pusch(28);
    request.pusch_due = slot_point(29);
    intake.write(request);
    intake.write(UlSurroundings::request(29));
    intake.end_slot(28);
    EXPECT_EQ(intake.take_names(), Names{"Late 28"});
    EXPECT_EQ(intake.take_errors(), Names{"Format 28"});
    intake.end_slot(29);
    EXPECT_EQ(intake.take_names(), Names{"Slot 29"});
    // Behind a slot that is received: closed behind it, too.
    intake.set_time(36, 0);
    intake.write(UlSurroundings::request(38));
    request = with_pusch(39);
    request.pusch_due = slot_point(39);
    intake.write(request);
    intake.end_slot(38);
    EXPECT_EQ(intake.take_names(), (Names{"Slot 38", "Late 39"}));
    intake.end_slot(39);
    EXPECT_TRUE(intake.take_names().empty());
    EXPECT_EQ(intake.take_errors(), Names{"Format 39"});
    // Behind a special slot it is not there for the plan either.
    intake.set_time(45, 0);
    intake.write(UlSurroundings::request(47));
    request.slot = slot_point(48);
    intake.write(request);
    intake.end_slot(47);
    EXPECT_EQ(intake.take_names(), Names{"Slot 47"});
    intake.end_slot(48);
    EXPECT_EQ(intake.take_names(), Names{"Late 48"});
    EXPECT_EQ(intake.take_errors(), Names{"Format 48"});
    // Without a PUSCH it means nothing.
    request.pusch.clear();
    request.slot = slot_point(58);
    intake.set_time(56, 0);
    intake.write(request);
    intake.end_slot(58);
    EXPECT_EQ(intake.take_names(), Names{"Slot 58"});
  }
  const std::vector<void (*)(UlTtiRequest&, uint32_t)> lists = {
      [](UlTtiRequest& r, uint32_t) { r.pusch.resize(kMaxPusch); },
      [](UlTtiRequest& r, uint32_t) { r.pucch.resize(kMaxPucch); },
      [](UlTtiRequest& r, uint32_t) { r.prach.resize(kMaxPrach); },
      [](UlTtiRequest& r, uint32_t) { r.harq_release.resize(kMaxHarqRelease); }};
  for (size_t i = 0; i < lists.size(); ++i) {
    SCOPED_TRACE(testing::Message() << "list " << i);
    Intake intake;
    UlTtiRequest request = UlSurroundings::request(28);
    lists[i](request, 0);
    i == 0   ? set_size(request.pusch, kMaxPusch + 1)
    : i == 1 ? set_size(request.pucch, 0xFFFF'FFFF)
    : i == 2 ? set_size(request.prach, kMaxPrach + 1)
             : set_size(request.harq_release, 1'000);
    intake.write(request);
    intake.end_slot(28);
    const std::vector<UlSlotJob> jobs = intake.take_jobs();
    ASSERT_EQ(jobs.size(), 1U);
    EXPECT_EQ(jobs[0].type, Job::Late);
    EXPECT_EQ(jobs[0].request.pusch.size(), i == 0 ? kMaxPusch : 0);
    EXPECT_EQ(jobs[0].request.pucch.size(), i == 1 ? kMaxPucch : 0);
    EXPECT_EQ(jobs[0].request.prach.size(), i == 2 ? kMaxPrach : 0);
    EXPECT_EQ(jobs[0].request.harq_release.size(), i == 3 ? kMaxHarqRelease : 0);
    EXPECT_EQ(intake.take_errors(), Names{"Format 28"});
  }
}

// A slot that will never come must not block the ring for those behind.
TEST(UlIntake, RefusesRequestsForNoSlot) {
  Intake intake;
  intake.set_time(25, 0);
  // Tick 25 is for slot 28; a tick may come a little before the clock reaches its slot.
  for (const int64_t slot : {26, 39}) {
    intake.write(UlSurroundings::request(slot));
    intake.run();
    EXPECT_EQ(intake.take_names(), Names{"Late " + std::to_string(slot)});
    EXPECT_EQ(intake.take_errors(), Names{"Format " + std::to_string(slot)});
  }
  UlTtiRequest request = UlSurroundings::request(28);
  request.slot.slot = 28;
  intake.write(request);
  request = UlSurroundings::request(29);
  request.slot.sfn = 1'024;
  intake.write(request);
  intake.run();
  EXPECT_EQ(intake.take_names().size(), 2U);
  EXPECT_EQ(intake.take_errors().size(), 2U);
  intake.write(UlSurroundings::request(28));
  intake.end_slot(28);
  EXPECT_EQ(intake.take_names(), Names{"Slot 28"});
  EXPECT_EQ(intake.take_errors(), Names{"Late 29"});
}

// --- Stop and Step -------------------------------------------------------------------------------

TEST(UlIntake, StopWaitsForTheSlotInReception) {
  Intake intake;
  const uint32_t half = intake.slot_samples() / 2;
  for (const int64_t slot : {28, 29}) {
    intake.write(UlSurroundings::request(slot));
  }
  intake.set_time(28, 260);
  intake.tell(28, 0, half);
  intake.control(Control::Stop);
  intake.run();
  EXPECT_TRUE(intake.take_names().empty());
  intake.set_time(29, 100);
  intake.tell(28, half, half);
  intake.run();
  EXPECT_EQ(intake.take_names(), (Names{"Slot 28", "Late 29", "Stop"}));
  EXPECT_TRUE(intake.take_errors().empty());
}

// The radio has nothing more to say: 150 us behind the slot the Stop goes on.
TEST(UlIntake, StopDoesNotWaitForSamplesThatAreOverdue) {
  Intake intake;
  intake.write(UlSurroundings::request(28));
  intake.set_time(28, 260);
  intake.tell(28, 0, intake.slot_samples() / 2);
  intake.control(Control::Stop);
  intake.set_time(29, 149);
  intake.run();
  EXPECT_TRUE(intake.take_names().empty());
  intake.set_time(29, 151);
  intake.run();
  const std::vector<UlSlotJob> jobs = intake.take_jobs();
  ASSERT_EQ(jobs.size(), 2U);
  EXPECT_EQ(jobs[0].type, Job::Slot);
  EXPECT_EQ(jobs[0].lost_samples, intake.slot_samples() / 2);
  EXPECT_EQ(jobs[1].type, Job::Stop);
  EXPECT_TRUE(intake.take_errors().empty()) << "after a Stop L2 owes no request";
}

TEST(UlIntake, InSteppedModeOnlyAStepMakesItWork) {
  Intake intake(backend::make_cell({}), {.realtime = false});
  intake.write(UlSurroundings::request(27));
  intake.write(UlSurroundings::request(28));
  intake.end_slot(27);
  intake.end_slot(28);
  EXPECT_TRUE(intake.take_names().empty());
  EXPECT_TRUE(intake.take_errors().empty());
  intake.control(Control::Step);
  intake.run();
  EXPECT_EQ(intake.take_names(), (Names{"Slot 27+", "Slot 28", "Step"}));
  EXPECT_EQ(intake.take_errors(), Names{"Late 29"});
}

// --- PRACH ---------------------------------------------------------------------------------------

struct PrachSlot {
  PrachSlot()
      : file(vectors::VectorFile::open("uplink/prach.vec")), preamble(file["a2_20mhz/p31"]) {
    cell = backend::make_cell(
        {.n_rb = static_cast<uint16_t>(preamble["carrier_n_rb"].integer()),
         .offset_to_carrier = static_cast<uint16_t>(preamble["offset_to_carrier"].integer())});
    cell.prach.zcz_config = static_cast<uint8_t>(preamble["zcz_config"].integer());
    cell.prach.root_sequence_index =
        static_cast<uint16_t>(preamble["root_sequence_index"].integer());
    cell.prach.freq_start_crb = static_cast<uint16_t>(preamble["bwp_start"].integer() +
                                                      preamble["freq_start_rb"].integer());
  }
  std::vector<cs16> samples() const {
    std::vector<cs16> slot(size_t{15} * cell.fft_size);
    size_t n = static_cast<size_t>(preamble["start_sample"].integer());
    for (const cf32 x : preamble["samples"].array<cf32>()) {
      slot.at(n++) = {static_cast<int16_t>(std::lrint(40 * x.real())),
                      static_cast<int16_t>(std::lrint(40 * x.imag()))};
    }
    return slot;
  }
  PrachPdu pdu() const {
    return {.format = kPrachFormatA2,
            .start_symbol = static_cast<uint8_t>(preamble["start_symbol"].integer()),
            .n_occasions_time = 1,
            .fd_occasion = 0};
  }

  vectors::VectorFile file;
  const vectors::Case& preamble;
  ConfigRequest cell;
};

TEST(UlIntake, FindsPreamblesBehindTheJob) {
  const PrachSlot prach;
  Intake intake(prach.cell);
  UlTtiRequest request = UlSurroundings::request(39);
  PrachPdu wrong = prach.pdu();
  wrong.fd_occasion = 1;
  request.prach.push_back(wrong);
  request.prach.push_back(prach.pdu());
  intake.set_time(36, 0);
  intake.write(request);
  intake.put_samples(39, prach.samples());
  intake.end_slot(39);
  EXPECT_EQ(intake.take_names(), Names{"Slot 39"});
  const std::vector<PhyIndication> found = intake.take_rx();
  ASSERT_EQ(found.size(), 2U);
  EXPECT_EQ(found[0].type, PhyIndication::Type::Error);
  EXPECT_EQ(found[0].error.code, ErrorCode::InvalidPdu);
  EXPECT_EQ(found[0].error.pdu_type, PduType::Prach);
  EXPECT_EQ(found[0].error.pdu, 0U);
  EXPECT_EQ(found[1].type, PhyIndication::Type::Rach);
  EXPECT_EQ(found[1].slot, slot_point(39));
  EXPECT_EQ(found[1].rach.preamble_index, prach.preamble["preamble_index"].integer());

  // Nothing of it if samples are missing, or the PRACH is not in UL symbols.
  intake.set_time(57, 0);
  request.slot = slot_point(59);
  intake.write(request);
  intake.put_samples(59, prach.samples());
  intake.end_slot(59, 1);
  EXPECT_TRUE(intake.take_rx().empty());
  UlTtiRequest special = UlSurroundings::request(67);
  special.prach.push_back(prach.pdu());
  intake.set_time(65, 0);
  intake.write(special);
  intake.end_slot(67);
  EXPECT_EQ(intake.take_errors(), Names{"Pdu 67"});
}

TEST(UlIntake, LooksForPreamblesWithoutAGrid) {
  const PrachSlot prach;
  Intake intake(prach.cell);
  for (uint8_t grid = 0; intake.rings.grid_free.try_pop(grid);) {
  }
  UlTtiRequest request = UlSurroundings::request(39);
  request.prach.push_back(prach.pdu());
  intake.set_time(36, 0);
  intake.write(request);
  intake.put_samples(39, prach.samples());
  intake.end_slot(39);
  EXPECT_EQ(intake.take_names(), Names{"Late 39"});
  EXPECT_EQ(intake.take_rx().size(), 1U);
}

// As for the OFDM symbols: too late from the start, and while the samples are read. Without a grid
// nothing else has looked at them before.
TEST(UlIntake, FindsNoPreambleInOverwrittenSamples) {
  const PrachSlot prach;
  for (const SlotClock::Mode clock : {SlotClock::Mode::stepped, SlotClock::Mode::realtime}) {
    SCOPED_TRACE(clock == SlotClock::Mode::stepped ? "before" : "meanwhile");
    Intake intake(prach.cell, {.clock = clock});
    for (uint8_t grid = 0; intake.rings.grid_free.try_pop(grid);) {
    }
    UlTtiRequest request = UlSurroundings::request(1'039);
    request.prach.push_back(prach.pdu());
    intake.write(request);
    intake.put_samples(1'039, prach.samples());
    intake.tell_slot(1'039);
    intake.set_time(1'059, clock == SlotClock::Mode::stepped ? 1 : -10);
    intake.run();
    EXPECT_EQ(intake.take_names(), Names{"Late 1039"});
    EXPECT_TRUE(intake.take_rx().empty());
  }
}

// docs/platform.md 4.5: stage_us for every step of its 2.6.
TEST(UlIntake, MeasuresEverySymbolAndThePrach) {
  const PrachSlot prach;
  Intake intake(prach.cell);
  const auto count = [](const char* stage) {
    return metrics::histogram("stage_us", stage).snapshot().count;
  };
  const uint64_t symbols = count("l1_ofdm");
  const uint64_t prachs = count("l1_prach");
  intake.write(UlSurroundings::request(27));
  intake.end_slot(27);
  EXPECT_EQ(count("l1_ofdm"), symbols + 4);
  EXPECT_EQ(count("l1_prach"), prachs);
  UlTtiRequest request = UlSurroundings::request(39);
  request.prach.push_back(prach.pdu());
  intake.set_time(36, 0);
  intake.write(request);
  intake.end_slot(39);
  EXPECT_EQ(count("l1_ofdm"), symbols + 4 + kSymbolsPerSlot);
  EXPECT_EQ(count("l1_prach"), prachs + 1);
}

// docs/phy.md 6.1: what does not fit into ind_rx is dropped and counted.
TEST(UlIntake, DropsWhatDoesNotFitIntoTheRing) {
  Intake intake;
  const metrics::Counter& dropped = metrics::counter("ind_rx_dropped");
  const uint64_t before = dropped.value();
  for (int64_t period = 20; period < 20 + 10 * 40; period += 10) {
    intake.end_slot(period + 8);
    intake.end_slot(period + 9);
  }
  EXPECT_EQ(dropped.value(), before + 80 - 64);
  EXPECT_EQ(intake.take_rx().size(), 64U);
}

}  // namespace
}  // namespace gstack::phy
