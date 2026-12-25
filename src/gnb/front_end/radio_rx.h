#pragma once

#include <atomic>
#include <cstdint>

#include "common/buffer/notifier.h"
#include "common/rt/rt_path.h"
#include "common/time/slot_point.h"
#include "common/trace/trace.h"
#include "gnb/front_end/radio_shared.h"

namespace gstack::gnb {

// Loop of radio-rx: receives the samples and makes the slot ticks, the only place that does
// (platform.md 2.6, 3.5). Two positions are independent of each other: the next sample, which
// comes when it comes, and the next tick, which is made 250 us after its slot began at the latest.
// Every tick is made once and in order while the cell runs, whatever the radio does.
//
// In stepped mode it is the driver of the whole cell (platform.md 3.3): each tick also gives
// ran-slot its turn and calls L1::step().
//
// When the device is given up, the ticks go on from the clock, because ran-slot needs them to stop
// the cell. L1 is told that all samples are lost.
class RadioRx {
 public:
  explicit RadioRx(const RadioEnvironment& env);

  // Set-up thread, while the loop does not run. slot: the first one that is received.
  void start(int64_t slot) noexcept;

  // One receive(). false: the thread is to end.
  GSTACK_RT bool run_once(const std::atomic<bool>& stop) noexcept;

  // Where a new stream can begin so that no tick is repeated and no sample received twice.
  int64_t resume_slot() const noexcept;

 private:
  // T(k) + 250 us: the last moment of tick k without its samples.
  static constexpr int64_t kTickGraceNs = 250'000;
  static constexpr int64_t kMaxTickDelaySlots = 6;
  static constexpr int32_t kNoDataTicks = 200;  // 100 ms
  // L1 waits for the samples of a slot for this long; then they count as lost. The buffers of the
  // device hold 3.6 to 5.3 ms (platform.md 1.3), so later ones hardly come. L1 cannot close the
  // requests of a slot before it hears of it. Until the next tick one more slot ends, so 10 may be
  // told at once: 4 of them have UL symbols in the patterns of phy.md 1.5, the most that one
  // L1::step() may get. With the 4 slots up to the target there are 6, and phy_ul holds 8.
  static constexpr int64_t kMaxPendingSlots = 9;
  // Stepped mode without a device: once the cell has been off for this long, all answers of L1 were
  // taken and there is nothing left to do. FrontEnd::restart() waits for that. Else the number of
  // ticks until the set-up thread comes would depend on the speed of the machine, and with it the
  // slot in which the next stream begins.
  static constexpr int32_t kDrainTicks = 8;

  GSTACK_RT void take_packet(uint32_t lost) noexcept;
  GSTACK_RT bool tick(const std::atomic<bool>& stop) noexcept;
  GSTACK_RT void indicate(int64_t slot) noexcept;
  void step(int64_t slot) noexcept;
  // Realtime mode: the next tick is overdue by more than radio-rx may be late.
  GSTACK_RT bool is_late() const noexcept;
  // Makes the next tick one that lies ahead: a running cell gets it late, but none is left out;
  // without a cell the overdue ones do not count.
  GSTACK_RT void skip_ticks() noexcept;
  GSTACK_RT void give_up(RestartCause cause) noexcept;
  GSTACK_RT bool coast(const std::atomic<bool>& stop) noexcept;

  // Tells L1 about [begin, end) of one slot, and that everything between the last call and begin is
  // lost.
  GSTACK_RT void tell_l1(SampleTime begin, SampleTime end, uint32_t lost) noexcept;
  GSTACK_RT bool push_chunk(SampleTime begin, SampleTime end, uint32_t lost) noexcept;
  GSTACK_RT void lose_until(SampleTime end) noexcept { tell_l1(end, end, 0); }

  template <class Ready>
  bool wait_until(const std::atomic<bool>& stop, Ready ready) noexcept;

  RadioEnvironment env_;
  Notifier& ul_notifier_;
  const trace::EventId tick_event_;

  SampleTime next_sample_ = 0;
  SampleTime told_ = 0;  // L1 knows about all samples before
  int64_t next_tick_ = 0;
  bool cell_on_ = false;        // ticks are made
  int32_t silent_ticks_ = 0;    // since the last samples
  uint32_t lost_in_slot_ = 0;   // stepped mode
  bool coasting_ = false;       // the device is given up
  int64_t coast_delay_ = 0;     // slots by which the ticks stay late then
  int32_t ticks_cell_off_ = 0;  // while coasting
};

}  // namespace gstack::gnb
