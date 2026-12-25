// The measured speed of a core (phy.md 5.4, r_i) from the times of whole blocks, some of them with
// interruptions. The proportions are those of an E core: 46 rows, Z_c = 384 (phy.md 5.3).

#include "phy/ldpc/cpu/core_speed.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <random>

namespace gstack::phy {
namespace {

using detail::IterationTime;
using detail::next_speed_ratio;

constexpr double kIteration = 26'600;  // ns
constexpr double kFirst = 0.86;        // of an iteration: it has no messages to take out
constexpr double kStart = 2'000;       // loading the block

double model(int iterations) { return kStart + (iterations - 1 + kFirst) * kIteration; }

// Blocks on a core that takes `slowdown` times as long as the model says.
class Core {
 public:
  explicit Core(double slowdown) : slowdown_(slowdown) {}

  double after_block(double before, int iterations, double interrupted = 0.02) {
    IterationTime iteration;
    double block = time_of(kStart, 0);
    for (int i = 0; i < iterations; ++i) {
      const double time = time_of(i == 0 ? kFirst * kIteration : kIteration, interrupted);
      iteration.add(static_cast<uint64_t>(time));
      block += time;
    }
    return next_speed_ratio(before, static_cast<uint8_t>(iterations),
                            static_cast<double>(iteration.undisturbed()) / kIteration,
                            block / model(iterations));
  }

 private:
  // 1 % of noise, and now and then something else runs for up to 100 us.
  double time_of(double model_ns, double interrupted) {
    const double extra = unit_(random_) < interrupted ? 100'000 * unit_(random_) : 0;
    return model_ns * slowdown_ * (1 + 0.01 * (unit_(random_) - 0.5)) + extra;
  }

  double slowdown_;
  std::mt19937_64 random_{1};
  std::uniform_real_distribution<double> unit_;
};

TEST(LdpcCoreSpeed, ReadsAKnownSlowdown) {
  for (const double slowdown : {1.0, 1.2, 2.1}) {
    Core core(slowdown);
    double ratio = 1;
    for (int block = 0; block < 2000; ++block) {
      ratio = core.after_block(ratio, 4 + block % 5);
      ASSERT_NEAR(ratio, slowdown, 0.02 * slowdown) << "block " << block;
    }
  }
}

TEST(LdpcCoreSpeed, FallsStepByStep) {
  Core core(1.2);
  EXPECT_NEAR(core.after_block(2.8, 8, 0), 2.8 - 1.6 / 16, 0.01);
  // Whatever the number of iterations is: at a high SNR no block needs more than one.
  for (const int iterations : {1, 2, 3, 8}) {
    double ratio = 2.8;
    for (int block = 0; block < 200; ++block) {
      ratio = core.after_block(ratio, iterations);
    }
    EXPECT_NEAR(ratio, 1.2, 0.02 * 1.2) << iterations << " iterations";
  }
}

TEST(LdpcCoreSpeed, OneIterationDoesNotRaiseIt) {
  Core core(2);
  EXPECT_EQ(core.after_block(1, 1), 1);
  EXPECT_EQ(core.after_block(1.1, 1), 1.1);
  EXPECT_NEAR(core.after_block(1, 3, 0), 2, 0.02 * 2);
}

// A core that has become twice as slow, and blocks that run out of time behind their second
// iteration: the shorter one, the first, tells most of it.
TEST(LdpcCoreSpeed, TwoIterationsRaiseItAsFarAsBothSay) {
  Core core(2);
  EXPECT_NEAR(core.after_block(1, 2, 0), kFirst * 2, 0.02 * 2);
  EXPECT_NEAR(core.after_block(1.9, 2, 0), 1.9, 0.02 * 2);
  // An interruption of either one is none of the core.
  for (const bool first : {true, false}) {
    IterationTime iteration;
    iteration.add(first ? 500 : 86);
    iteration.add(first ? 100 : 500);
    const double shorter = static_cast<double>(iteration.undisturbed()) / 100;
    EXPECT_EQ(shorter, first ? 1 : 0.86);
    EXPECT_EQ(next_speed_ratio(1, 2, shorter, 3), 1);
  }
}

// The first iteration counts until the second one is there.
TEST(LdpcCoreSpeed, TheFirstIterationIsNoMeasure) {
  IterationTime iteration;
  iteration.add(86);
  EXPECT_EQ(iteration.shortest(), 86);
  iteration.add(110);
  EXPECT_EQ(iteration.shortest(), 110);
  iteration.add(100);
  iteration.add(105);
  EXPECT_EQ(iteration.shortest(), 100);
  EXPECT_EQ(iteration.undisturbed(), 100);
}

TEST(LdpcCoreSpeed, StaysWithinItsLimits) {
  EXPECT_EQ(next_speed_ratio(1, 8, 0.5, 0.5), 1);
  EXPECT_EQ(next_speed_ratio(1, 8, 1e9, 1e9), detail::kMaxSpeedRatio);
}

}  // namespace
}  // namespace gstack::phy
