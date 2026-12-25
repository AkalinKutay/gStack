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

Fft::Fft(size_t size, FftDirection direction, FftPlanning planning,
         std::chrono::duration<double> measuring_limit)
    : size_(size) {
  GSTACK_ASSERT(size > 0 && size <= size_t{std::numeric_limits<int>::max()});
  GSTACK_ASSERT(measuring_limit.count() >= 0);  // FFTW takes a negative one for none
  AlignedVector<cf32> in(size);
  AlignedVector<cf32> out(size);
  const auto make_plan = [&](unsigned effort) {
    // Buffered plans call malloc() in every execution.
    return fftwf_plan_dft_1d(static_cast<int>(size), fftw_cast(in.data()), fftw_cast(out.data()),
                             direction == FftDirection::Forward ? FFTW_FORWARD : FFTW_BACKWARD,
                             effort | FFTW_PRESERVE_INPUT | FFTW_NO_BUFFERING);
  };

  const std::lock_guard lock(planner_mutex());
  if (planning == FftPlanning::Measured) {
    fftwf_set_timelimit(measuring_limit.count());
    plan_.reset(make_plan(FFTW_PATIENT));
    fftwf_set_timelimit(FFTW_NO_TIMELIMIT);
  }
  if (plan_ == nullptr) {
    fftwf_forget_wisdom();  // an earlier measurement would decide instead
    plan_.reset(make_plan(FFTW_ESTIMATE));
  }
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
