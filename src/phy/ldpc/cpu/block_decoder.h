#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "common/rt/rt_path.h"
#include "common/types.h"
#include "phy/crc/polynomial.h"
#include "phy/ldpc/cpu/kernels.h"
#include "phy/ldpc/decoder.h"

namespace gstack::phy::detail {

// Decodes one code block at a time: row-layered offset min-sum with int8 values (phy.md 4.1). The
// caller decides when to stop. One per worker.
class BlockDecoder {
 public:
  explicit BlockDecoder(const LdpcKernels& kernels = ldpc_kernels()) noexcept : kernels_(kernels) {}

  // Takes what describes the code from the job and copies the n_cb LLRs of the block.
  GSTACK_RT void start(const LdpcJob& job, const int8_t* llr) noexcept;

  GSTACK_RT void iterate() noexcept {
    kernels_.iterate(ws_);
    ++ws_.iteration;
  }

  // Decides the information bits: whether their CRC holds and none of them is still unknown.
  [[nodiscard]] GSTACK_RT bool crc_holds() noexcept;

  // The first out_bits bits as of the last crc_holds(); writes no byte behind them.
  GSTACK_RT void write(uint8_t* bits) const noexcept;

  // For tests: a posteriori LLR of an information bit or of a parity bit of rows 0 to 3.
  [[nodiscard]] int8_t posterior(size_t bit) const noexcept;

 private:
  const LdpcKernels& kernels_;
  CrcType crc_ = CrcType::Crc24B;
  uint16_t info_bits_ = 0, out_bits_ = 0;
  // With room for what hard_decisions() writes behind the last bit.
  alignas(kCacheLine) std::array<uint8_t, size_t{22} * kMaxLiftingSize / 8 + 16> info_{};
  LdpcWorkspace ws_{};
};

}  // namespace gstack::phy::detail
