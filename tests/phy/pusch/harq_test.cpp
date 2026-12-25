// The life of an UL HARQ record (phy.md 6.1), rate dematching into its soft buffer, the job for the
// LDPC decoder, and the result of a TB (phy.md 4.1). No decoder runs here: the tests write what it
// would.

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <random>
#include <span>
#include <vector>

#include "common/buffer/buffer_ptr.h"
#include "common/rt/guard.h"
#include "phy/api/messages.h"
#include "phy/crc/crc.h"
#include "phy/ldpc/rate_match.h"
#include "phy/uplink/harq_buffer.h"
#include "phy/uplink/pusch_decoding.h"
#include "phy/uplink/pusch_grant.h"
#include "tests/phy/pusch/pusch_chain.h"
#include "tests/phy/pusch/pusch_pdus.h"

namespace gstack::phy {
namespace {

using test::HarqMemory;
using test::kCell;
using test::kCell40;
using test::make_pdu;

constexpr HarqBuffer::Limits kLimits = {.max_ue = 2, .max_ul_harq = 16, .max_carrier_n_rb = 106};

PuschGrant grant_of(const PuschPdu& pdu, const PuschCell& cell = kCell) {
  PuschGrant grant;
  EXPECT_TRUE(make_pusch_grant(cell, 8, pdu, grant));
  return grant;
}

// 40 MHz, 64QAM with R = 0.75: several code blocks.
PuschPdu large_pdu() {
  return make_pdu({.n_rb = 40, .qam_order = 6, .code_rate_x10240 = 7720, .carrier_n_rb = 106});
}

std::vector<int8_t> random_llr(std::mt19937_64& random, size_t n) {
  std::vector<int8_t> llr(n);
  std::generate(llr.begin(), llr.end(),
                [&] { return static_cast<int8_t>(static_cast<int>(random() % 81) - 40); });
  return llr;
}

// phy.md 6.5: 14 code blocks at 106 PRBs, 7 at 51; (16 * 32 + 16) * 14 * 25344 bytes.
TEST(HarqBuffer, Sizes) {
  EXPECT_EQ(HarqBuffer::max_code_blocks(106), 14U);
  EXPECT_EQ(HarqBuffer::max_code_blocks(51), 7U);
  EXPECT_EQ(HarqBuffer::required_bytes({32, 16, 106}), size_t{528} * 14 * 25344);
}

// The table of phy.md 6.1, a column at a time.
class HarqRecordLife : public testing::Test {
 protected:
  HarqRecord* receive(const PuschPdu& pdu) {
    const PuschGrant grant = grant_of(pdu);
    const rt::RtScope scope;
    return harq_.accepts(pdu, grant) ? harq_.record_for(pdu, grant) : nullptr;
  }
  // As combine() and describe_job() leave it.
  void decode(HarqRecord& record) {
    const PuschGrant grant = grant_of(pdu_);
    combine(grant, std::vector<int8_t>(grant.g_bits, 1), record);
    describe_job(record, job_);
  }
  void end_job(HarqRecord& record) {
    for (LdpcCodeBlock& block : job_.cbs) {
      block.status = CbStatus::CrcFail;
    }
    BufferRef tb{};
    EXPECT_FALSE(conclude(job_, record, harq_, crc_, tb));
  }
  size_t blocks_in_use() {
    std::vector<BufferPtr> rest;
    while (BufferPtr block = memory_.pool->try_acquire()) {
      rest.push_back(std::move(block));
    }
    return kBlocks - rest.size();
  }

  static constexpr uint32_t kBlocks = 3;
  HarqMemory memory_{kLimits, kBlocks};
  HarqBuffer& harq_ = memory_.harq;
  PuschPdu pdu_ = make_pdu({});
  LdpcJob job_{};
  CrcEntry crc_{};
};

TEST_F(HarqRecordLife, WithoutARecord) {
  // A retransmission whose first transmission was lost is received like a new TB.
  for (const bool new_data : {true, false}) {
    pdu_.new_data = new_data;
    HarqRecord* const record = receive(pdu_);
    ASSERT_NE(record, nullptr);
    EXPECT_TRUE(record->empty);
    EXPECT_TRUE(static_cast<bool>(record->tb));
    EXPECT_EQ(record->tb.bytes().size(), pdu_.tb_size_bytes + 2U);  // CRC16
    EXPECT_EQ(harq_.find(pdu_.rnti, pdu_.harq_id), record);
    EXPECT_EQ(harq_.find(pdu_.rnti, 6), nullptr);
    EXPECT_EQ(harq_.find(0x4602, pdu_.harq_id), nullptr);
    harq_.release({pdu_.rnti, static_cast<uint16_t>(1U << pdu_.harq_id)});
    EXPECT_EQ(harq_.size(), 0U);
  }
  harq_.miss(pdu_);
  harq_.release({pdu_.rnti, 0xFFFF});
  EXPECT_EQ(harq_.size(), 0U);
}

TEST_F(HarqRecordLife, IdleRecord) {
  HarqRecord* const first = receive(pdu_);
  ASSERT_NE(first, nullptr);
  decode(*first);
  end_job(*first);
  const uint64_t rows = first->active_rows;
  const uint8_t* const block = first->tb.bytes().data();

  // Combined: the same record with its block.
  PuschPdu again = pdu_;
  again.new_data = false;
  again.rv = 2;
  EXPECT_EQ(receive(again), first);
  EXPECT_FALSE(first->empty);
  EXPECT_EQ(first->active_rows, rows);
  EXPECT_EQ(first->tb.bytes().data(), block);
  // Dtx of a retransmission changes nothing, that of a new TB ends the record.
  harq_.miss(again);
  EXPECT_EQ(harq_.find(pdu_.rnti, pdu_.harq_id), first);
  harq_.miss(pdu_);
  EXPECT_EQ(harq_.size(), 0U);
  EXPECT_EQ(blocks_in_use(), 0U);

  // A new TB replaces the old one.
  HarqRecord* const second = receive(pdu_);
  ASSERT_NE(second, nullptr);
  decode(*second);
  end_job(*second);
  HarqRecord* const third = receive(pdu_);
  ASSERT_NE(third, nullptr);
  EXPECT_TRUE(third->empty);
  EXPECT_EQ(third->active_rows, 0U);
  EXPECT_EQ(harq_.size(), 1U);
  EXPECT_EQ(blocks_in_use(), 1U);
  harq_.release({pdu_.rnti, 0xFFFF});
  EXPECT_EQ(harq_.size(), 0U);
  EXPECT_EQ(blocks_in_use(), 0U);
}

TEST_F(HarqRecordLife, RecordThatIsBeingDecoded) {
  PuschPdu again = pdu_;
  again.new_data = false;
  const auto open = [&] {
    HarqRecord* const record = receive(pdu_);
    EXPECT_NE(record, nullptr);
    decode(*record);
    return record;
  };
  HarqRecord* record = open();
  // A retransmission now is an error of L2.
  EXPECT_EQ(receive(again), nullptr);
  harq_.miss(again);
  EXPECT_FALSE(job_.cancel.load());
  EXPECT_EQ(harq_.find(pdu_.rnti, pdu_.harq_id), record);

  // A new TB, its Dtx, HarqRelease and Stop detach it: the memory stays until the job ends.
  const auto expect_detached = [&](size_t others) {
    EXPECT_TRUE(record->detached);
    EXPECT_TRUE(job_.cancel.load());
    EXPECT_TRUE(static_cast<bool>(record->tb));
    EXPECT_EQ(harq_.size(), 1 + others);
    EXPECT_EQ(blocks_in_use(), 1 + others);
    // Whatever the decoder has made of the blocks.
    job_.cbs[0].status = CbStatus::Ok;
    BufferRef tb{};
    EXPECT_FALSE(conclude(job_, *record, harq_, crc_, tb));
    EXPECT_EQ(crc_.pusch.state, DetState::NotProcessed);
    EXPECT_FALSE(crc_.tb_ok);
    EXPECT_FALSE(crc_.deadline_hit);
    EXPECT_EQ(harq_.size(), others);
    EXPECT_EQ(blocks_in_use(), others);
  };
  HarqRecord* const next = receive(pdu_);
  ASSERT_NE(next, nullptr);
  EXPECT_NE(next, record);
  EXPECT_NE(next->soft, record->soft);
  EXPECT_EQ(harq_.find(pdu_.rnti, pdu_.harq_id), next);
  expect_detached(1);
  harq_.release_all();
  EXPECT_EQ(harq_.size(), 0U);

  record = open();
  harq_.miss(pdu_);
  EXPECT_EQ(harq_.find(pdu_.rnti, pdu_.harq_id), nullptr);
  expect_detached(0);
  record = open();
  harq_.release({pdu_.rnti, 1U << 5});
  expect_detached(0);
  record = open();
  harq_.release_all();
  expect_detached(0);
}

TEST_F(HarqRecordLife, ReleaseTakesOnlyTheProcessesOfTheMask) {
  for (const uint16_t rnti : {uint16_t{0x4601}, uint16_t{0x4602}}) {
    for (uint8_t id = 0; id < 16; ++id) {
      pdu_.rnti = rnti;
      pdu_.harq_id = id;
      ASSERT_NE(receive(pdu_), nullptr);
    }
  }
  EXPECT_EQ(harq_.size(), 32U);
  harq_.release({0x4602, 0x8005});
  EXPECT_EQ(harq_.size(), 29U);
  for (uint8_t id = 0; id < 16; ++id) {
    EXPECT_NE(harq_.find(0x4601, id), nullptr);
    EXPECT_EQ(harq_.find(0x4602, id) == nullptr, id == 0 || id == 2 || id == 15) << int{id};
  }
}

TEST_F(HarqRecordLife, WithoutABlockTheLlrsAreKept) {
  std::vector<BufferPtr> all;
  while (BufferPtr block = memory_.pool->try_acquire()) {
    all.push_back(std::move(block));
  }
  HarqRecord* const record = receive(pdu_);
  ASSERT_NE(record, nullptr);
  EXPECT_FALSE(static_cast<bool>(record->tb));
  const PuschGrant grant = grant_of(pdu_);
  combine(grant, std::vector<int8_t>(grant.g_bits, 9), *record);
  EXPECT_EQ(record->active_rows, grant.rows);

  // The retransmission gets the block that has become free.
  all.pop_back();
  pdu_.new_data = false;
  EXPECT_EQ(receive(pdu_), record);
  EXPECT_TRUE(static_cast<bool>(record->tb));
  EXPECT_FALSE(record->empty);
  EXPECT_EQ(*std::max_element(record->llr(0), record->llr(0) + grant.segmentation.n_cb), 9);
}

TEST_F(HarqRecordLife, NoRecordLeft) {
  // 2 UEs of 16 processes and 16 for detached records.
  for (uint16_t i = 0; i < 48; ++i) {
    pdu_.rnti = i;
    ASSERT_NE(receive(pdu_), nullptr) << i;
  }
  pdu_.rnti = 48;
  const PuschGrant grant = grant_of(pdu_);
  EXPECT_TRUE(harq_.accepts(pdu_, grant));
  EXPECT_EQ(harq_.record_for(pdu_, grant), nullptr);
  // The present ones go on.
  pdu_.rnti = 7;
  EXPECT_NE(receive(pdu_), nullptr);
}

TEST(HarqBuffer, RefusesARetransmissionOfAnotherTb) {
  HarqMemory memory(kLimits, 2);
  PuschPdu pdu = make_pdu({});
  ASSERT_NE(memory.harq.record_for(pdu, grant_of(pdu)), nullptr);
  pdu.new_data = false;
  EXPECT_TRUE(memory.harq.accepts(pdu, grant_of(pdu)));
  PuschPdu other = pdu;
  other.tb_size_bytes += 8;
  EXPECT_FALSE(memory.harq.accepts(other, grant_of(other)));
  other = pdu;
  other.ldpc_base_graph = 3 - pdu.ldpc_base_graph;
  EXPECT_FALSE(memory.harq.accepts(other, grant_of(other)));
  other = pdu;
  other.tbs_lbrm_bytes = 15372;
  EXPECT_FALSE(memory.harq.accepts(other, grant_of(other)));
  // Another MCS, place or redundancy version is no other TB.
  other = pdu;
  other.qam_order = 6;
  other.freq.n_vrb = 7;
  other.rv = 3;
  EXPECT_TRUE(memory.harq.accepts(other, grant_of(other)));
  other.new_data = true;
  other.tb_size_bytes += 8;
  PuschGrant grant = grant_of(pdu);
  EXPECT_TRUE(memory.harq.accepts(other, grant));
}

// 51 PRBs have 7 code blocks at most; a soft buffer has no room for an eighth.
TEST(HarqBuffer, RefusesMoreCodeBlocksThanItHolds) {
  HarqMemory memory({.max_ue = 1, .max_ul_harq = 1, .max_carrier_n_rb = 51}, 1);
  PuschPdu pdu = make_pdu({.n_rb = 51, .qam_order = 8, .code_rate_x10240 = 9480});
  EXPECT_EQ(grant_of(pdu).segmentation.n_blocks, 7);
  EXPECT_TRUE(memory.harq.accepts(pdu, grant_of(pdu)));
  pdu.new_data = false;
  pdu.tb_size_bytes = 8 * 8424 / 8 - 3;
  EXPECT_EQ(grant_of(pdu).segmentation.n_blocks, 8);
  EXPECT_FALSE(memory.harq.accepts(pdu, grant_of(pdu)));
}

// Four redundancy versions against rate_dematch() for every code block, which has tests of its own.
TEST(PuschDecoding, CombinesTheTransmissions) {
  HarqMemory memory(kLimits, 1);
  std::mt19937_64 random(1);
  PuschPdu pdu = large_pdu();
  std::vector<std::vector<int8_t>> expected;
  uint64_t rows = 0;
  HarqRecord* record = nullptr;
  for (const uint8_t rv : {uint8_t{0}, uint8_t{2}, uint8_t{3}, uint8_t{1}}) {
    pdu.rv = rv;
    const PuschGrant grant = grant_of(pdu, kCell40);
    const uint32_t n_blocks = grant.segmentation.n_blocks;
    ASSERT_GT(n_blocks, 2U);
    const std::vector<int8_t> llr = random_llr(random, grant.g_bits);
    expected.resize(n_blocks, std::vector<int8_t>(grant.segmentation.n_cb));

    const UlPlanTb plan = plan_tb(pdu, grant, memory.harq);
    record = memory.harq.record_for(pdu, grant);
    ASSERT_NE(record, nullptr);
    // What an earlier TB has left there.
    if (pdu.new_data) {
      std::fill_n(record->soft, n_blocks * HarqRecord::kStride, int8_t{77});
    }
    {
      const rt::RtScope scope;
      combine(grant, llr, *record);
    }
    size_t at = 0;
    for (uint32_t r = 0; r < n_blocks; ++r) {
      const uint32_t e = grant.coded_bits(r);
      rate_dematch(grant.rate_matching, std::span(llr).subspan(at, e), pdu.new_data,
                   expected[r].data());
      rows |= transmitted_rows(grant.rate_matching, grant.coded_bits(n_blocks - 1));
      at += e;
      ASSERT_TRUE(std::equal(expected[r].begin(), expected[r].end(), record->llr(r))) << r;
    }
    ASSERT_EQ(at, llr.size());
    EXPECT_EQ(record->active_rows, rows);
    EXPECT_EQ(plan.active_rows, rows);
    EXPECT_EQ(plan.n_cb, n_blocks);
    EXPECT_EQ(plan.base_graph, 1);
    EXPECT_EQ(plan.lifting_size, grant.segmentation.lifting_size);
    pdu.new_data = false;
  }
}

class PuschResult : public testing::Test {
 protected:
  void SetUp() override {
    grant_ = grant_of(pdu_, kCell40);
    n_blocks_ = grant_.segmentation.n_blocks;
    ASSERT_GE(n_blocks_, 3U);
    record_ = memory_.harq.record_for(pdu_, grant_);
    combine(grant_, std::vector<int8_t>(grant_.g_bits, 1), *record_);
    // A TB with its CRC, as the decoder writes it.
    std::mt19937_64 random(3);
    tb_.resize(pdu_.tb_size_bytes);
    std::generate(tb_.begin(), tb_.end(), [&] { return static_cast<uint8_t>(random()); });
    with_crc_ = tb_;
    const uint32_t crc24 = crc(CrcType::Crc24A, tb_.data(), 8 * tb_.size());
    for (const int shift : {16, 8, 0}) {
      with_crc_.push_back(static_cast<uint8_t>(crc24 >> shift));
    }
  }
  // Runs the job: the blocks of the mask are right, the others end with bad.
  void decode(uint32_t ok_mask, CbStatus bad, uint8_t iterations) {
    describe_job(*record_, job_);
    const size_t size = grant_.segmentation.out_bits / size_t{8};
    const uint8_t* const begin = record_->tb.bytes().data();
    for (LdpcCodeBlock& block : job_.cbs) {
      const auto r = static_cast<size_t>(block.bits - begin) / size;
      const bool ok = (ok_mask >> r & 1) != 0;
      if (ok) {
        std::memcpy(block.bits, with_crc_.data() + r * size, size);
      }
      block.status = ok ? CbStatus::Ok : bad;
      block.iterations = static_cast<uint8_t>(iterations + (ok ? 0 : 1));
    }
  }
  bool end() {
    const rt::RtScope scope;
    return conclude(job_, *record_, memory_.harq, crc_, ref_);
  }
  uint32_t all() const { return (1U << n_blocks_) - 1; }

  HarqMemory memory_{kLimits, 2};
  PuschPdu pdu_ = large_pdu();
  PuschGrant grant_{};
  uint32_t n_blocks_ = 0;
  HarqRecord* record_ = nullptr;
  LdpcJob job_{};
  CrcEntry crc_{};
  BufferRef ref_{};
  std::vector<uint8_t> tb_, with_crc_;
};

TEST_F(PuschResult, DescribesTheJob) {
  describe_job(*record_, job_);
  const LdpcSegmentation& code = grant_.segmentation;
  EXPECT_EQ(job_.base_graph, code.base_graph);
  EXPECT_EQ(job_.lifting_size, code.lifting_size);
  EXPECT_EQ(job_.n_cb, code.n_cb);
  EXPECT_EQ(job_.info_bits, code.info_bits);
  EXPECT_EQ(job_.filler_bits, code.filler_bits);
  EXPECT_EQ(job_.out_bits, code.out_bits);
  EXPECT_EQ(job_.active_rows, grant_.rows);
  EXPECT_EQ(job_.crc, CbCrc::Crc24B);
  EXPECT_FALSE(job_.cancel.load());
  EXPECT_EQ(job_.cbs_left.load(), n_blocks_);
  ASSERT_EQ(job_.cbs.size(), n_blocks_);
  for (uint32_t r = 0; r < n_blocks_; ++r) {
    EXPECT_EQ(job_.cbs[r].llr, record_->llr(r));
    EXPECT_EQ(reinterpret_cast<uintptr_t>(job_.cbs[r].llr) % kCacheLine, 0U);
    EXPECT_EQ(job_.cbs[r].bits, record_->tb.bytes().data() + size_t{r} * (code.out_bits / 8U));
    EXPECT_EQ(job_.cbs[r].status, CbStatus::NotDecoded);
  }
}

TEST_F(PuschResult, RightTb) {
  decode(all(), CbStatus::CrcFail, 3);
  ASSERT_TRUE(end());
  EXPECT_TRUE(crc_.tb_ok);
  EXPECT_EQ(crc_.pusch.state, DetState::Present);
  EXPECT_FALSE(crc_.deadline_hit);
  EXPECT_EQ(crc_.n_cb, n_blocks_);
  EXPECT_EQ(crc_.cb_ok_mask, all());
  EXPECT_EQ(crc_.ldpc_iterations, 3);
  // The window is the TB without its CRC, and the right to the block has moved on.
  const BufferPtr block = BufferPtr::adopt(ref_);
  EXPECT_TRUE(std::equal(tb_.begin(), tb_.end(), block.bytes().begin(), block.bytes().end()));
  EXPECT_EQ(memory_.harq.size(), 0U);
}

TEST_F(PuschResult, OnlyTheMissingCodeBlocksAreDecodedAgain) {
  decode(all() & ~2U, CbStatus::CrcFail, 5);
  EXPECT_FALSE(end());
  EXPECT_EQ(crc_.pusch.state, DetState::Present);
  EXPECT_FALSE(crc_.tb_ok);
  EXPECT_FALSE(crc_.deadline_hit);
  EXPECT_EQ(crc_.cb_ok_mask, all() & ~2U);
  EXPECT_EQ(crc_.ldpc_iterations, 6);

  pdu_.new_data = false;
  pdu_.rv = 2;
  const PuschGrant again = grant_of(pdu_, kCell40);
  EXPECT_EQ(plan_tb(pdu_, again, memory_.harq).n_cb, 1);
  ASSERT_EQ(memory_.harq.record_for(pdu_, again), record_);
  std::vector<std::vector<int8_t>> expected;
  for (uint32_t r = 0; r < n_blocks_; ++r) {
    expected.emplace_back(record_->llr(r), record_->llr(r) + again.segmentation.n_cb);
  }
  std::mt19937_64 random(4);
  const std::vector<int8_t> llr = random_llr(random, again.g_bits);
  combine(again, llr, *record_);
  // Every block has its own part of the LLRs, also behind one that takes none: those of a decoded
  // block are of no use any more.
  size_t at = 0;
  for (uint32_t r = 0; r < n_blocks_; ++r) {
    const uint32_t e = again.coded_bits(r);
    if (r == 1) {
      rate_dematch(again.rate_matching, std::span(llr).subspan(at, e), false, expected[r].data());
    }
    at += e;
    EXPECT_TRUE(std::equal(expected[r].begin(), expected[r].end(), record_->llr(r))) << r;
  }
  EXPECT_EQ(record_->active_rows, grant_.rows | again.rows);

  decode(2U, CbStatus::CrcFail, 1);
  ASSERT_EQ(job_.cbs.size(), 1U);
  EXPECT_EQ(job_.cbs[0].llr, record_->llr(1));
  EXPECT_EQ(job_.cbs_left.load(), 1);
  ASSERT_TRUE(end());
  EXPECT_EQ(crc_.cb_ok_mask, all());
  const BufferPtr block = BufferPtr::adopt(ref_);
  EXPECT_TRUE(std::equal(tb_.begin(), tb_.end(), block.bytes().begin(), block.bytes().end()));
}

// phy.md 4.1: the deadline outweighs a wrong CRC. Both a job that was never submitted and one that
// ran out of time end here, and keep what they have.
TEST_F(PuschResult, Deadline) {
  describe_job(*record_, job_);
  EXPECT_FALSE(end());
  EXPECT_TRUE(crc_.deadline_hit);
  EXPECT_FALSE(crc_.tb_ok);
  EXPECT_EQ(crc_.pusch.state, DetState::Present);
  EXPECT_EQ(crc_.cb_ok_mask, 0);
  EXPECT_EQ(memory_.harq.size(), 1U);

  // Neither the first nor the last block tells it.
  decode(1U, CbStatus::NotDecoded, 4);
  job_.cbs[n_blocks_ - 1].status = CbStatus::CrcFail;
  EXPECT_FALSE(end());
  EXPECT_TRUE(crc_.deadline_hit);
  EXPECT_EQ(crc_.cb_ok_mask, 1);
}

// All CRC24B are right, but the TB is not: one of them has missed an error. If the blocks stayed
// marked, no retransmission could ever repair the TB.
TEST_F(PuschResult, WrongTbWithRightCodeBlocks) {
  with_crc_[20] ^= 0x10;
  decode(all(), CbStatus::CrcFail, 2);
  EXPECT_FALSE(end());
  EXPECT_FALSE(crc_.tb_ok);
  EXPECT_FALSE(crc_.deadline_hit);
  EXPECT_EQ(crc_.cb_ok_mask, all());
  EXPECT_EQ(memory_.harq.size(), 1U);
  with_crc_[20] ^= 0x10;
  decode(all(), CbStatus::CrcFail, 2);
  EXPECT_EQ(job_.cbs.size(), n_blocks_);
  EXPECT_TRUE(end());
  const BufferPtr block = BufferPtr::adopt(ref_);
  EXPECT_EQ(block.bytes()[20], tb_[20]);
}

}  // namespace
}  // namespace gstack::phy
