#pragma once

#include <array>
#include <cstddef>
#include <span>

#include "common/rt/rt_path.h"
#include "common/types.h"
#include "phy/api/messages.h"
#include "phy/ofdm/fftw/fft.h"
#include "phy/ofdm/ofdm_fft.h"
#include "phy/uplink/prach_tables.h"

namespace gstack::phy {

// Every preamble of an occasion at most once.
using PrachDetections = StaticVector<RachEntry, kPrachPreambles>;

// Random access preambles in radio samples (phy.md 3.2). The object holds the FFT plans of all cell
// configurations up to max_fft_size and working memory: one per thread, made at start-up.
class PrachDetector {
 public:
  // max_n_rx: up to kMaxPrachRx.
  PrachDetector(size_t max_fft_size, size_t max_n_rx, FftPlanning planning);

  // Looks for preambles in one occasion of the PDU, 0 to pdu.n_occasions_time - 1; is_valid(tables,
  // pdu) holds. samples: for each of the tables.n_rx antennas the whole slot,
  // slot_samples(tables.fft_size) long, of which only the symbols of the occasion must have
  // arrived. Overwrites found.
  //
  // Only for PDUs with one occasion: the end of a preamble that comes late lies in the next
  // occasion and is reported there as other preambles.
  //
  // RachEntry.timing_advance is the delay of the strongest path, 0 for one that comes early.
  // snr_db is the ratio per subcarrier and antenna, as in TS 38.104 V17.23.0 8.1.1; power_dbfs is
  // the mean power of the samples of the preamble. Both are means over the antennas and count the
  // strongest path alone. What a strong preamble leaves at other delays counts as noise: snr_db
  // does not rise above some 13 dB for A2 and 9 dB for B4.
  GSTACK_RT void detect(const PrachTables& tables, const PrachPdu& pdu, size_t occasion,
                        std::span<const std::span<const cs16>> samples,
                        PrachDetections& found) noexcept;

 private:
  using Spectrum = std::array<cf32, kPrachLength>;
  using Profile = std::array<float, kPrachProfileSize>;

  GSTACK_RT void take_spectrum(const PrachTables& tables, size_t symbol, size_t first_bin,
                               std::span<const cs16> samples, Spectrum& spectrum) noexcept;
  GSTACK_RT void make_profile(const PrachTables& tables, size_t root) noexcept;
  GSTACK_RT void search(const PrachTables& tables, size_t root, float noise, RachEntry entry,
                        PrachDetections& found) const noexcept;

  detail::OfdmFft window_fft_;
  Fft profile_fft_;
  AlignedVector<cf32> lines_, delays_;            // input and output of profile_fft_
  AlignedVector<Spectrum> spectra_;               // by antenna
  AlignedVector<Profile> profiles_;               // by root
  std::array<float, kPrachPreambles> highest_{};  // value of each of them
};

}  // namespace gstack::phy
