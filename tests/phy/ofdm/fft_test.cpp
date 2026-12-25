// Fft with both kinds of planning, against the vectors of tests/reference.

#include "phy/ofdm/fftw/fft.h"

#include <fftw3.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include "common/rt/guard.h"
#include "tests/common/rt_guard/require.h"
#include "tests/phy/ofdm/ofdm_test_util.h"
#include "tests/vectors/io/vector_file.h"

GSTACK_REQUIRE_RT_GUARD();

namespace gstack::phy {
namespace {

using vectors::VectorFile;

constexpr FftDirection kDirections[] = {FftDirection::Forward, FftDirection::Inverse};

const char* field_of(FftDirection direction) {
  return direction == FftDirection::Forward ? "forward" : "inverse";
}

AlignedVector<cf32> transform(const Fft& fft, std::span<const cf32> x) {
  const AlignedVector<cf32> in(x.begin(), x.end());
  AlignedVector<cf32> out(x.size());
  {
    const rt::RtScope scope;
    fft.run(in.data(), out.data());
  }
  EXPECT_TRUE(std::ranges::equal(in, x)) << "the input has changed";
  return out;
}

double error_of(std::span<const cf32> out, std::span<const cf32> expected) {
  Evm error;
  for (size_t i = 0; i < out.size(); ++i) {
    error.add(out[i], expected[i]);
  }
  return error.value();
}

// Relative rms error; one rounding to single precision alone makes 0x1p-25 or so.
constexpr double kMaxError = 5e-7;

// Calls test(x, direction, expected) for 512 points, those of the PRACH detector, and for
// kOfdmFftSizes.
template <class Test>
void for_each_vector(const Test& test) {
  const VectorFile file = VectorFile::open("ofdm/dft.vec");
  ASSERT_EQ(file.cases().size(), 5U);
  for (const auto& c : file.cases()) {
    for (const FftDirection direction : kDirections) {
      SCOPED_TRACE(testing::Message() << c.name() << ' ' << field_of(direction));
      test(c["x"].template array<cf32>(), direction, c[field_of(direction)].template array<cf32>());
    }
  }
}

TEST(Fft, EstimatedPlansEqualTheVectors) {
  for_each_vector(
      [](std::span<const cf32> x, FftDirection direction, std::span<const cf32> expected) {
        const Fft fft(x.size(), direction, FftPlanning::Estimated);
        EXPECT_EQ(fft.size(), x.size());
        EXPECT_LE(error_of(transform(fft, x), expected), kMaxError);
      });
}

// One test for both, because every measured plan may take kFftMeasuringLimit.
TEST(Fft, MeasuredPlansEqualTheVectorsAndLeaveTheEstimatedOnesAlone) {
  for_each_vector(
      [](std::span<const cf32> x, FftDirection direction, std::span<const cf32> expected) {
        fftwf_forget_wisdom();  // the state in which a new process begins
        const Fft fft(x.size(), direction, FftPlanning::Measured);
        EXPECT_EQ(fft.size(), x.size());
        EXPECT_LE(error_of(transform(fft, x), expected), kMaxError);

        const auto run_estimated = [&] {
          return transform(Fft(x.size(), direction, FftPlanning::Estimated), x);
        };
        const AlignedVector<cf32> after_measurement = run_estimated();
        fftwf_forget_wisdom();
        EXPECT_EQ(run_estimated(), after_measurement);
      });
}

// FFTW stops at its estimate if it has no time at all, and at the best plan so far if it has less
// than it needs (FFTW manual, fftwf_set_timelimit()).
TEST(Fft, MeasurementsStopAtTheLimit) {
  using namespace std::chrono_literals;
  for_each_vector(
      [](std::span<const cf32> x, FftDirection direction, std::span<const cf32> expected) {
        fftwf_forget_wisdom();
        const Fft unmeasured(x.size(), direction, FftPlanning::Measured, 0ms);
        const AlignedVector<cf32> out = transform(unmeasured, x);
        EXPECT_LE(error_of(out, expected), kMaxError);
        const Fft shortened(x.size(), direction, FftPlanning::Measured, 100ms);
        EXPECT_LE(error_of(transform(shortened, x), expected), kMaxError);
        EXPECT_EQ(transform(Fft(x.size(), direction, FftPlanning::Estimated), x), out);
      });
}

// FFTW keeps a limit until it gets another one.
TEST(Fft, LimitIsNotLeftToOthers) {
  const Fft fft(768, FftDirection::Forward, FftPlanning::Measured, std::chrono::seconds(0));
  fftwf_forget_wisdom();
  AlignedVector<cf32> in(16);
  AlignedVector<cf32> out(16);
  // With FFTW_WISDOM_ONLY there is a plan only if the measurements before came to their end.
  for (const unsigned flags : {FFTW_MEASURE, FFTW_MEASURE | FFTW_WISDOM_ONLY}) {
    const fftwf_plan plan =
        fftwf_plan_dft_1d(16, reinterpret_cast<fftwf_complex*>(in.data()),
                          reinterpret_cast<fftwf_complex*>(out.data()), FFTW_FORWARD, flags);
    EXPECT_NE(plan, nullptr);
    fftwf_destroy_plan(plan);
  }
}

// Plans are made and used in all threads at once; one more is shared.
TEST(Fft, ThreadsDoNotDisturbEachOther) {
  const VectorFile file = VectorFile::open("ofdm/dft.vec");
  const auto& c = file["n1536"];
  const std::span<const cf32> x = c["x"].array<cf32>();
  const Fft shared(x.size(), FftDirection::Forward, FftPlanning::Estimated);
  std::vector<double> errors(4, 1);
  std::vector<std::thread> threads;
  threads.reserve(errors.size());
  for (double& error : errors) {
    threads.emplace_back([&] {
      double largest = 0;
      for (int i = 0; i < 20; ++i) {
        for (const FftDirection direction : kDirections) {
          const Fft own(x.size(), direction, FftPlanning::Estimated);
          largest =
              std::max(largest, error_of(transform(own, x), c[field_of(direction)].array<cf32>()));
        }
        largest = std::max(largest, error_of(transform(shared, x), c["forward"].array<cf32>()));
      }
      error = largest;
    });
  }
  for (std::thread& thread : threads) {
    thread.join();
  }
  for (const double error : errors) {
    EXPECT_LE(error, kMaxError);
  }
}

TEST(FftDeathTest, NeedsAlignedSeparateArrays) {
  const Fft fft(768, FftDirection::Forward, FftPlanning::Estimated);
  AlignedVector<cf32> a(800);
  AlignedVector<cf32> b(800);
  EXPECT_DEATH(fft.run(a.data() + 1, b.data()), "fatal");
  EXPECT_DEATH(fft.run(a.data(), b.data() + 1), "fatal");
  EXPECT_DEATH(fft.run(a.data(), a.data()), "fatal");
  EXPECT_DEATH(Fft(0, FftDirection::Forward, FftPlanning::Estimated), "fatal");
}

}  // namespace
}  // namespace gstack::phy
