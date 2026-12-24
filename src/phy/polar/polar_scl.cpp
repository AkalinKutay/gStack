#include "phy/polar/polar_scl.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>

#include "common/simd/cpu.h"
#include "phy/crc/crc.h"
#include "phy/polar/encoder_uci.h"
#include "phy/polar/rate_match.h"

namespace gstack::phy {
namespace detail {
namespace {

struct KernelList {
  std::array<const PolarSclKernels*, 2> table{};
  size_t size = 0;
};

const KernelList& runnable() noexcept {
  static const KernelList list = [] {
    KernelList kernels;
    kernels.table[kernels.size++] = &scalar::kPolarScl;
#if GSTACK_HAVE_AVX2
    if (simd::cpu().avx2) {
      kernels.table[kernels.size++] = &avx2::kPolarScl;
    }
#endif
    return kernels;
  }();
  return list;
}

// Chosen before main(): the first call on a real-time thread must not read the environment.
const PolarSclKernels& kernels() noexcept {
  static const PolarSclKernels& chosen = *runnable().table[runnable().size - 1];
  return chosen;
}
[[maybe_unused]] const PolarSclKernels& at_startup = kernels();

// Mean magnitude of the LLRs that the decoder starts with. Eight bits must hold sums of many of
// them as well as resolve the small ones; chosen by simulation (tests/bench/polar).
constexpr int32_t kMeanMagnitude = 8;

// Scales the LLRs of d to kMeanMagnitude, so that the result does not depend on the scale the
// demodulator uses. Integer arithmetic: the same decisions on every machine. Returns false if no
// LLR says anything.
bool scale(const PolarCode& code, const int16_t* d, int8_t* channel) noexcept {
  const size_t n = code.n;
  int32_t sum = 0;
  for (size_t i = 0; i < n; ++i) {
    sum += d[i] == kPolarKnownZero ? 0 : std::abs(int32_t{d[i]});
  }
  if (sum == 0) {
    return false;
  }
  // In units of 1/256. The limits keep every product within 32 bits and take kPolarKnownZero to
  // 127.
  const auto received = static_cast<int32_t>(std::min(n, size_t{code.params.e}));
  const int32_t factor = std::clamp((kMeanMagnitude * 256 * received + sum / 2) / sum, 1, 65535);
  for (size_t i = 0; i < n; ++i) {
    const int32_t value = d[i];
    const int32_t scaled = std::min((std::abs(value) * factor + 128) >> 8, 127);
    channel[i] = static_cast<int8_t>(value < 0 ? -scaled : scaled);
  }
  return true;
}

}  // namespace

std::span<const PolarSclKernels* const> runnable_polar_scl_kernels() noexcept {
  return std::span(runnable().table).first(runnable().size);
}

bool polar_scl_decode(const PolarSclKernels& kernels, PolarSclState& state, const PolarCode& code,
                      const int8_t* llr, CrcType type, uint32_t remainder, uint8_t* c) noexcept {
  alignas(kCacheLine) int16_t d[kMaxPolarN];
  polar_rate_dematch(code, llr, d);
  const size_t k = code.params.k;
  if (!scale(code, d, state.channel.data())) {
    // The codeword of all zeros would win and pass the CRC.
    std::fill_n(c, (k + 7) / 8, uint8_t{0});
    return false;
  }
  kernels.run(state, code);

  std::array<uint8_t, kPolarListSize> order = {0, 1, 2, 3, 4, 5, 6, 7};
  const auto better = [&](uint8_t a, uint8_t b) noexcept {
    return state.metric[a] != state.metric[b] ? state.metric[a] < state.metric[b] : a < b;
  };
  std::sort(order.begin(), order.end(), better);
  std::array<uint8_t, 164> pattern{};
  if (code.params.i_il) {
    polar_input_interleaver(k, pattern);
  }
  const auto read = [&](size_t path) noexcept {
    if (!code.params.i_il) {
      kernels.path_bits(state, code, path, c);
      return;
    }
    std::array<uint8_t, 24> interleaved{};
    kernels.path_bits(state, code, path, interleaved.data());
    std::fill_n(c, (k + 7) / 8, uint8_t{0});
    for (size_t i = 0; i < k; ++i) {
      const uint32_t bit = uint32_t{interleaved[i / 8]} >> (7 - i % 8) & 1;
      c[pattern[i] / 8] = static_cast<uint8_t>(c[pattern[i] / 8] | bit << (7 - pattern[i] % 8));
    }
  };
  for (const uint8_t path : order) {
    read(path);
    if (crc(type, c, k) == remainder) {
      return true;
    }
  }
  read(order[0]);
  return false;
}

}  // namespace detail

bool PolarSclDecoder::decode(const PolarCode& code, const int8_t* llr, CrcType type,
                             uint32_t remainder, uint8_t* c) noexcept {
  return detail::polar_scl_decode(detail::kernels(), state_, code, llr, type, remainder, c);
}

bool PolarSclDecoder::decode_uci(size_t a_bits, size_t e_uci, const int8_t* llr,
                                 uint8_t* a) noexcept {
  if (a_bits < kMinPolarUciBits || a_bits > kMaxPolarUciBits) {
    return false;
  }
  const UciPolarLayout layout = uci_polar_layout(a_bits, e_uci);
  PolarCode code;
  if (layout.e > kMaxPolarE || !make_polar_code(polar_uci_params(layout.k, layout.e), code)) {
    return false;
  }
  const size_t payload = size_t{layout.k} - crc_length(layout.crc);
  std::fill_n(a, (a_bits + 7) / 8, uint8_t{0});
  bool valid = true;
  size_t to = 0;
  for (size_t block = 0; block < layout.code_blocks; ++block) {
    std::array<uint8_t, kMaxPolarN / 8> c{};
    valid = decode(code, llr + block * layout.e, layout.crc, 0, c.data()) && valid;
    const size_t filler = block == 0 ? layout.filler_bits : 0;
    valid = valid && (filler == 0 || (c[0] & 0x80) == 0);
    copy_bits(c.data(), filler, a, to, payload - filler);
    to += payload - filler;
  }
  return valid;
}

}  // namespace gstack::phy
