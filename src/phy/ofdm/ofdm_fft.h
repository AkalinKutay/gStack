#pragma once

#include <vector>

#include "common/types.h"
#include "phy/ofdm/fftw/fft.h"
#include "phy/ofdm/symbol_timing.h"

namespace gstack::phy::detail {

// The plans of one direction for every size of a cell configuration, with the arrays they work on.
class OfdmFft {
 public:
  OfdmFft(FftDirection direction, size_t max_fft_size, FftPlanning planning)
      : in_(max_fft_size), out_(max_fft_size) {
    GSTACK_ASSERT(is_ofdm_fft_size(max_fft_size));
    for (const size_t size : kOfdmFftSizes) {
      if (size <= max_fft_size) {
        plans_.emplace_back(size, direction, planning);
      }
    }
  }

  // Input of the next run(size). Tables of a cell that is too large stop here, before anything is
  // written.
  GSTACK_RT cf32* in(size_t size) noexcept {
    GSTACK_ASSERT(size <= in_.size());
    return in_.data();
  }
  const cf32* out() const noexcept { return out_.data(); }

  GSTACK_RT void run(size_t size) noexcept {
    for (const Fft& plan : plans_) {
      if (plan.size() == size) {
        plan.run(in_.data(), out_.data());
        return;
      }
    }
    fatal(__FILE__, __LINE__, "no plan of this size");
  }

 private:
  std::vector<Fft> plans_;
  AlignedVector<cf32> in_, out_;
};

}  // namespace gstack::phy::detail
