#pragma once

#include <algorithm>
#include <cstdint>

#include "common/rt/rt_path.h"

namespace gstack::phy::detail {

// The time of an iteration of one code block, in ticks. An interruption makes only the iteration
// longer in which it happens, so the shortest one tells the speed of the core. The first one is
// shorter than the others, on E cores by up to 14 %, because it has no messages to take out: it
// only counts until there is another one.
class IterationTime {
 public:
  GSTACK_RT void add(uint64_t ticks) noexcept {
    ++count_;
    first_ = count_ == 1 ? ticks : first_;
    shortest_ = count_ <= 2 ? ticks : std::min(shortest_, ticks);
  }
  [[nodiscard]] uint64_t shortest() const noexcept { return shortest_; }
  // The same for the speed of the core. If there are only two, either may have been interrupted:
  // the shorter one, which is too short rather than too long.
  [[nodiscard]] uint64_t undisturbed() const noexcept {
    return count_ <= 2 ? std::min(first_, shortest_) : shortest_;
  }

 private:
  uint64_t first_ = 0;
  uint64_t shortest_ = 0;
  uint32_t count_ = 0;
};

inline constexpr double kMaxSpeedRatio = 65535;  // what WorkerPool::report_ratio() can take

// r_i of phy.md 5.4 after a block: time on this core relative to the cost model, at least 1.
// iteration: IterationTime::undisturbed(), block: the whole block, both relative to the model. A
// slow core is noticed at once, a fast one again only step by step.
//
// With fewer than three iterations, the block as a whole, of which the model knows how short its
// first iteration is, may lower the ratio but not raise it, since its time may be that of an
// interruption. Two iterations may raise it as far as both of them say. Without that, a core that
// has become so slow that its blocks run out of time behind the second one would never be noticed.
[[nodiscard]] GSTACK_RT inline double next_speed_ratio(double before, uint8_t iterations,
                                                       double iteration, double block) noexcept {
  const double lowered = std::min(block, before);
  const double measured = iterations >= 3   ? iteration
                          : iterations == 2 ? std::max(iteration, lowered)
                                            : lowered;
  return std::clamp(std::max(measured, before - (before - measured) / 16), 1.0, kMaxSpeedRatio);
}

}  // namespace gstack::phy::detail
