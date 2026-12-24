// Fft with both kinds of planning, against the vectors of tests/reference.

#include "phy/ofdm/fftw/fft.h"

#include <fftw3.h>
#include <gtest/gtest.h>

#include <algorithm>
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

class FftPlan : public testing::TestWithParam<FftPlanning> {};
constexpr const auto planning_name = [](const auto& info) {
  return info.param == FftPlanning::Measured ? "measured" : "estimated";
};
INSTANTIATE_TEST_SUITE_P(Phy, FftPlan,
                         testing::Values(FftPlanning::Estimated, FftPlanning::Measured),
                         planning_name);

// 512 points are those of the PRACH detector, the others kOfdmFftSizes.
TEST_P(FftPlan, EqualsTheVectors) {
  const VectorFile file = VectorFile::open("ofdm/dft.vec");
  ASSERT_EQ(file.cases().size(), 5U);
  for (const auto& c : file.cases()) {
    const std::span<const cf32> x = c["x"].array<cf32>();
    for (const FftDirection direction : kDirections) {
      const Fft fft(x.size(), direction, GetParam());
      EXPECT_EQ(fft.size(), x.size());
      // Relative rms error; one rounding to single precision alone makes 0x1p-25 or so.
      EXPECT_LE(error_of(transform(fft, x), c[field_of(direction)].array<cf32>()), 5e-7)
          << c.name() << ' ' << field_of(direction);
    }
  }
}

TEST(Fft, EstimatedPlansDoNotDependOnMeasurements) {
  const VectorFile file = VectorFile::open("ofdm/dft.vec");
  for (const char* name : {"n768", "n1536"}) {
    const std::span<const cf32> x = file[name]["x"].array<cf32>();
    for (const FftDirection direction : kDirections) {
      const auto run = [&] {
        return transform(Fft(x.size(), direction, FftPlanning::Estimated), x);
      };
      const Fft measured(x.size(), direction, FftPlanning::Measured);
      const AlignedVector<cf32> after_measurement = run();
      fftwf_forget_wisdom();  // the state in which a new process begins
      EXPECT_EQ(run(), after_measurement) << name << ' ' << field_of(direction);
    }
  }
}

// Plans are made, used and destroyed in all threads at once; one more is shared.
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
    EXPECT_LE(error, 5e-7);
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
