#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>

#include "common/rt/rt_path.h"
#include "common/types.h"

struct fftwf_plan_s;  // of fftw3.h, which only fft.cpp needs

namespace gstack::phy {

enum class FftDirection : uint8_t { Forward, Inverse };

enum class FftPlanning : uint8_t {
  // Times the candidates on this machine (FFTW_PATIENT) up to a limit: the fastest, but seconds per
  // size, and two runs of a program may round differently because they may choose differently.
  Measured,
  // Chooses by operation count. The results do not depend on the speed of the machine, as the
  // stepped mode of L1 demands (phy.md 6.5).
  Estimated,
};

// Limit of the measurements for one size and direction; further objects with the same ones take
// none. CpuL1 has at most 9 of these pairs (4 sizes in 2 directions, 512 points of the PRACH
// detector): 45 s at start-up. x86 needs up to 2.7 s and is not affected; the arm64 package of
// Ubuntu has no cycle counter (--with-slow-timer) and would need many minutes.
inline constexpr std::chrono::duration<double> kFftMeasuringLimit = std::chrono::seconds(5);

// Complex DFT of one size, not normalized: out[k] = sum_n in[n] * exp(-+j * 2 * pi * k * n / size),
// minus for Forward.
//
// Constructor and destructor belong to the start-up: they allocate and wait for each other in all
// threads, because FFTW protects nothing but the execution. run() may be called for one object from
// several threads at the same time.
class Fft {
 public:
  Fft(size_t size, FftDirection direction, FftPlanning planning,
      std::chrono::duration<double> measuring_limit = kFftMeasuringLimit);

  size_t size() const noexcept { return size_; }

  // Both arrays are aligned to kCacheLine and do not overlap; in keeps its values.
  GSTACK_RT void run(const cf32* in, cf32* out) const noexcept;

 private:
  struct Destroy {
    void operator()(fftwf_plan_s* plan) const noexcept;
  };

  std::unique_ptr<fftwf_plan_s, Destroy> plan_;
  size_t size_;
};

}  // namespace gstack::phy
