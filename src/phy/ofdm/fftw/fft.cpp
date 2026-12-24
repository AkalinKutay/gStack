#include "phy/ofdm/fftw/fft.h"

#include <fftw3.h>

#include <limits>
#include <mutex>

namespace gstack::phy {
namespace {

// Planner, wisdom and plan destruction share global state (FFTW manual, "Thread safety").
std::mutex& planner_mutex() noexcept {
  static std::mutex mutex;
  return mutex;
}

fftwf_complex* fftw_cast(cf32* samples) noexcept {
  return reinterpret_cast<fftwf_complex*>(samples);
}

bool is_aligned(const cf32* samples) noexcept {
  return reinterpret_cast<uintptr_t>(samples) % kCacheLine == 0;
}

}  // namespace

Fft::Fft(size_t size, FftDirection direction, FftPlanning planning) : size_(size) {
  GSTACK_ASSERT(size > 0 && size <= size_t{std::numeric_limits<int>::max()});
  AlignedVector<cf32> in(size);
  AlignedVector<cf32> out(size);
  // Buffered plans call malloc() in every execution.
  unsigned flags = FFTW_PRESERVE_INPUT | FFTW_NO_BUFFERING;

  const std::lock_guard lock(planner_mutex());
  if (planning == FftPlanning::Measured) {
    flags |= FFTW_PATIENT;
  } else {
    flags |= FFTW_ESTIMATE;
    fftwf_forget_wisdom();  // an earlier measurement would decide instead
  }
  plan_.reset(fftwf_plan_dft_1d(static_cast<int>(size), fftw_cast(in.data()), fftw_cast(out.data()),
                                direction == FftDirection::Forward ? FFTW_FORWARD : FFTW_BACKWARD,
                                flags));
  GSTACK_ASSERT(plan_ != nullptr);
}

void Fft::run(const cf32* in, cf32* out) const noexcept {
  GSTACK_ASSERT(is_aligned(in) && is_aligned(out) && in != out);
  // FFTW_PRESERVE_INPUT: the plan only reads in.
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast)
  fftwf_execute_dft(plan_.get(), fftw_cast(const_cast<cf32*>(in)), fftw_cast(out));
}

void Fft::Destroy::operator()(fftwf_plan_s* plan) const noexcept {
  const std::lock_guard lock(planner_mutex());
  fftwf_destroy_plan(plan);
}

}  // namespace gstack::phy
