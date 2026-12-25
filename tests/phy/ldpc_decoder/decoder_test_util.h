#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <random>
#include <span>
#include <utility>
#include <vector>

#include "common/exec/worker_pool.h"
#include "common/time/slot_clock.h"
#include "phy/crc/crc.h"
#include "phy/ldpc/cpu/cpu_decoder.h"
#include "phy/ldpc/decoder.h"
#include "phy/ldpc/encoder.h"
#include "phy/ldpc/rate_match.h"
#include "phy/ldpc/row_set.h"
#include "phy/ldpc/segmentation.h"
#include "tests/phy/ldpc_encoder/ldpc_test_util.h"

namespace gstack::phy::test {

inline constexpr int8_t kStrong = 40;  // an LLR of 10 without noise

constexpr CrcType crc_type_of(CbCrc crc) {
  return crc == CbCrc::Crc24B   ? CrcType::Crc24B
         : crc == CbCrc::Crc24A ? CrcType::Crc24A
                                : CrcType::Crc16;
}

// A code with filler_bits filler bits; n_cb = 0: the whole buffer.
inline LdpcSegmentation code_of(uint8_t base_graph, uint16_t z, uint16_t filler_bits, CbCrc crc,
                                uint16_t n_cb = 0) {
  const GraphSize size = kGraphSizes[base_graph - 1];
  const auto info = static_cast<uint16_t>(size.info_columns * z - filler_bits);
  return {.tb_bits = 0,
          .base_graph = base_graph,
          .n_blocks = 1,
          .lifting_size = z,
          .n_cb = n_cb != 0 ? n_cb : static_cast<uint16_t>((size.columns - 2) * z),
          .info_bits = info,
          .filler_bits = filler_bits,
          .out_bits = static_cast<uint16_t>(crc == CbCrc::Crc24B ? info - 24 : info),
          .crc = crc};
}

// Random information with its CRC, K' bits.
inline Bits random_info(std::mt19937_64& random, const LdpcSegmentation& code) {
  const CrcType type = crc_type_of(code.crc);
  const size_t length = crc_length(type);
  Bits info = random_bits(random, code.info_bits - length);
  const uint32_t parity = crc(type, pack(info).data(), info.size());
  for (size_t i = length; i-- > 0;) {
    info.push_back(static_cast<uint8_t>(parity >> i & 1));
  }
  return info;
}

inline LdpcCodedBits encoded(const LdpcSegmentation& code, const Bits& info) {
  LdpcInfoBits c{};
  to_words(info, c.words);
  LdpcCodedBits d{};
  encode(code.base_graph, code.lifting_size,
         (uint64_t{1} << kGraphSizes[code.base_graph - 1].rows) - 1, c, d);
  return d;
}

// A HARQ buffer, aligned as LdpcDecoder expects it, and the rows it makes active.
struct SoftBuffer {
  explicit SoftBuffer(const LdpcSegmentation& code) : llr(code.n_cb) {}

  AlignedVector<int8_t> llr;
  uint64_t rows = 0;
};

// Adds a transmission of e bits. channel(bit) turns a sent bit into an LLR.
template <class Channel>
void receive(const LdpcSegmentation& code, const LdpcCodedBits& d, uint8_t rv, uint8_t qm,
             uint32_t e, bool new_data, const Channel& channel, SoftBuffer& buffer) {
  const LdpcRateMatching rm = rate_matching(code, rv, qm);
  std::vector<uint8_t> f(e / 8 + 1);
  rate_match(rm, d, e, f.data(), 0);
  std::vector<int8_t> llr(e);
  for (size_t i = 0; i < e; ++i) {
    llr[i] = channel(static_cast<uint8_t>(f[i / 8] >> (7 - i % 8) & 1));
  }
  rate_dematch(rm, llr, new_data, buffer.llr.data());
  buffer.rows = (new_data ? 0 : buffer.rows) | transmitted_rows(rm, e);
}

inline int8_t noiseless(uint8_t bit) { return bit != 0 ? int8_t{-kStrong} : kStrong; }

inline void describe(const LdpcSegmentation& code, uint64_t rows, LdpcJob& job) {
  job.base_graph = code.base_graph;
  job.lifting_size = code.lifting_size;
  job.n_cb = code.n_cb;
  job.info_bits = code.info_bits;
  job.filler_bits = code.filler_bits;
  job.out_bits = code.out_bits;
  job.active_rows = rows;
  job.crc = code.crc;
}

// Decodes in the calling thread: the pool has no workers, and time stands still.
class SteppedDecoder {
 public:
  SteppedDecoder()
      : pool_(std::move(WorkerPool::create({}, {}, clock_).value())),
        decoder_(std::make_unique<CpuLdpcDecoder>(*pool_, std::span<const WorkerSpec>(), clock_,
                                                  LdpcCosts{})) {}

  SlotClock& clock() { return clock_; }
  WorkerPool& pool() { return *pool_; }
  LdpcDecoder& operator*() { return *decoder_; }
  LdpcDecoder* operator->() { return decoder_.get(); }

 private:
  SlotClock clock_{SlotClock::Mode::stepped, 1'000'000'000, 500'000, 0};  // one sample is one ns
  std::unique_ptr<WorkerPool> pool_;
  std::unique_ptr<CpuLdpcDecoder> decoder_;
};

struct Decoded {
  CbStatus status = CbStatus::NotDecoded;
  uint8_t iterations = 0;
  std::vector<uint8_t> bits;  // packed, out_bits
};

// One code block through the interface.
inline Decoded decode(LdpcDecoder& decoder, const LdpcSegmentation& code, const SoftBuffer& buffer,
                      uint64_t rows, uint8_t limit) {
  Decoded result{.bits = std::vector<uint8_t>(code.out_bits / size_t{8})};
  InlineExecutor executor;
  LdpcJob job{};
  describe(code, rows, job);
  job.deadline_ns = UINT64_MAX;
  job.iteration_limit.store(limit);
  job.cbs_left.store(1);
  job.cbs.push_back({buffer.llr.data(), result.bits.data(), CbStatus::NotDecoded, 0});
  job.completion = &executor;
  bool done = false;
  job.on_done = [&done](uint32_t) noexcept { done = true; };
  if (decoder.submit(job) && done) {
    result.status = job.cbs[0].status;
    result.iterations = job.cbs[0].iterations;
  }
  return result;
}

}  // namespace gstack::phy::test
