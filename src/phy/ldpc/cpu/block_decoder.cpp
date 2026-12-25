#include "phy/ldpc/cpu/block_decoder.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>

#include "common/simd/cpu.h"
#include "phy/crc/crc.h"
#include "phy/ldpc/row_set.h"

namespace gstack::phy::detail {
namespace {

struct KernelList {
  std::array<const LdpcKernels*, 2> table{};
  size_t size = 0;
};

const KernelList& runnable() noexcept {
  static const KernelList list = [] {
    KernelList kernels;
    kernels.table[kernels.size++] = &scalar::kLdpc;
#if GSTACK_HAVE_AVX2
    if (simd::cpu().avx2) {
      kernels.table[kernels.size++] = &avx2::kLdpc;
    }
#endif
    return kernels;
  }();
  return list;
}

constexpr CrcType crc_type(CbCrc crc) noexcept {
  switch (crc) {
    case CbCrc::Crc24A:
      return CrcType::Crc24A;
    case CbCrc::Crc16:
      return CrcType::Crc16;
    case CbCrc::Crc24B:
      break;
  }
  return CrcType::Crc24B;
}

// The LLRs of positions [begin, begin + z) of the circular buffer; 0 for what n_cb cuts off.
void copy_column(const LdpcJob& job, const int8_t* llr, size_t begin, int8_t* column) noexcept {
  const size_t z = job.lifting_size;
  const size_t from = std::min<size_t>(begin, job.n_cb);
  const size_t size = std::min(z, job.n_cb - from);
  std::copy_n(llr + from, size, column);
  std::fill_n(column + size, z - size, int8_t{0});
}

// Continues the z values at column periodically.
void repeat(int8_t* column, size_t z, size_t count) noexcept {
  for (size_t done = 0; done < count;) {
    const size_t size = std::min(z + done, count - done);
    std::memcpy(column + z + done, column, size);
    done += size;
  }
}

// Counts LLRs of 1 and -1 at the beginning of every column. One or two vectors tell enough, but no
// column may be left out: a transmission has long runs of bits with the same place in their
// modulation symbols. Zeros do not count. Most of them stand for bits that were not received, and
// the result may not depend on rows that have none of these.
class WeakLlrs {
 public:
  explicit WeakLlrs(size_t z) noexcept : vectors_(z < 2 * kLdpcLanes ? 1 : 2) {}

  // At least one vector long.
  void look_at(const int8_t* column) noexcept {
    for (size_t vector = 0; vector < vectors_; ++vector) {
      uint8_t weak = 0;  // as wide as the LLRs, for the sake of the compiler
      uint8_t received = 0;
      for (size_t i = 0; i < kLdpcLanes; ++i) {
        const int8_t llr = column[vector * kLdpcLanes + i];
        weak = static_cast<uint8_t>(weak + (llr == 1 || llr == -1 ? 1 : 0));
        received = static_cast<uint8_t>(received + (llr != 0 ? 1 : 0));
      }
      weak_ += weak;
      received_ += received;
    }
  }

  [[nodiscard]] bool many() const noexcept { return kWeakShare * weak_ > received_; }

 private:
  size_t vectors_;
  size_t weak_ = 0, received_ = 0;
};

}  // namespace

std::span<const LdpcKernels* const> runnable_ldpc_kernels() noexcept {
  return std::span(runnable().table).first(runnable().size);
}

// Chosen before main(): the first call on a real-time thread must not read the environment.
const LdpcKernels& ldpc_kernels() noexcept {
  static const LdpcKernels& chosen = *runnable().table[runnable().size - 1];
  return chosen;
}
[[maybe_unused]] const LdpcKernels& at_startup = ldpc_kernels();

void BlockDecoder::start(const LdpcJob& job, const int8_t* llr) noexcept {
  const BaseGraph& graph = kBaseGraphs[job.base_graph - 1];
  const size_t z = job.lifting_size;
  const size_t shared_columns = graph.info_columns + kCoreRowCount;
  crc_ = crc_type(job.crc);
  info_bits_ = job.info_bits;
  out_bits_ = job.out_bits;
  ws_.graph = &graph;
  ws_.shifts = graph.shift[lifting_index(job.lifting_size)];
  ws_.row_count = 0;
  for (size_t i = 0; i < graph.rows; ++i) {
    const uint8_t row = kRowOrder[job.base_graph - 1U][i];
    if ((job.active_rows >> row & 1) != 0) {
      ws_.rows[ws_.row_count++] = row;
    }
  }
  ws_.z = job.lifting_size;
  ws_.iteration = 0;
  ws_.rotation = {};
  ws_.buffer = {};

  // The first two columns are never sent (TS 38.212 V17.13.0 5.3.2).
  std::fill_n(ws_.shared[0][0], z, int8_t{0});
  std::fill_n(ws_.shared[0][1], z, int8_t{0});
  for (size_t column = 2; column < shared_columns; ++column) {
    copy_column(job, llr, (column - 2) * z, ws_.shared[0][column]);
  }
  // Filler bits are known zeros; in the buffer they are 0 like all that was not received.
  const size_t filler_end = size_t{job.info_bits} + job.filler_bits;
  for (size_t bit = job.info_bits; bit < filler_end;) {
    const size_t in_column = std::min(z - bit % z, filler_end - bit);
    std::fill_n(ws_.shared[0][bit / z] + bit % z, in_column, int8_t{127});
    bit += in_column;
  }
  WeakLlrs weak(z);
  for (size_t column = 0; column < shared_columns; ++column) {
    repeat(ws_.shared[0][column], z, kLdpcLanes);
    weak.look_at(ws_.shared[0][column]);
  }
  for (uint64_t rest = job.active_rows & ~kCoreRows; rest != 0; rest &= rest - 1) {
    const auto row = static_cast<size_t>(std::countr_zero(rest));
    int8_t* const parity = ws_.parity[row - kCoreRowCount];
    copy_column(job, llr, (graph.info_columns + row - 2) * z, parity);
    if (z < kLdpcLanes) {
      repeat(parity, z, kLdpcLanes - z);
    }
    weak.look_at(parity);
  }
  ws_.offsets = weak.many() ? kOffsetsForWeak : kOffsets;
}

bool BlockDecoder::crc_holds() noexcept {
  kernels_.hard_decisions(ws_, info_bits_, info_.data());
  if (crc(crc_, info_.data(), info_bits_) != 0) {
    return false;
  }
  // A bit that nothing is known of has the LLR 0 and counts as 0. After parity bits alone many of
  // them may be left, up to all, and the CRC of zeros holds.
  for (size_t column = 0; column * ws_.z < info_bits_; ++column) {
    if (std::memchr(ws_.shared[ws_.buffer[column]][column], 0, ws_.z) != nullptr) {
      return false;
    }
  }
  return true;
}

void BlockDecoder::write(uint8_t* bits) const noexcept {
  std::memcpy(bits, info_.data(), out_bits_ / 8U);
}

int8_t BlockDecoder::posterior(size_t bit) const noexcept {
  const size_t z = ws_.z;
  const size_t column = bit / z;
  const size_t rotation = ws_.rotation[column];
  const size_t at = bit % z >= rotation ? bit % z - rotation : bit % z + z - rotation;
  return ws_.shared[ws_.buffer[column]][column][at];
}

}  // namespace gstack::phy::detail
