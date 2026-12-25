// The PUSCH blocks of phy.md 5.4, each as l1-ul calls it: the front end (at most 168 thousand
// cycles for all PRBs of 40 MHz), rate dematching with HARQ combining (126 for a first
// transmission, 57 for the others) and the end of a TB (63). Items are resource elements, LLRs and
// bytes.

#include <benchmark/benchmark.h>

#include <algorithm>
#include <cstdint>
#include <random>
#include <span>
#include <vector>

#include "common/types.h"
#include "phy/api/messages.h"
#include "phy/common/resource_grid.h"
#include "phy/crc/crc.h"
#include "phy/uplink/harq_buffer.h"
#include "phy/uplink/pusch_decoding.h"
#include "phy/uplink/pusch_grant.h"
#include "phy/uplink/pusch_receiver.h"
#include "tests/phy/channel_estimator/uplink_channel.h"
#include "tests/phy/ldpc_encoder/cycle_counter.h"
#include "tests/phy/pusch/pusch_chain.h"
#include "tests/phy/pusch/pusch_pdus.h"
#include "tests/phy/pusch/pusch_transmitter.h"

namespace gstack::phy {
namespace {

using test::kCell40;
using test::make_pdu;
using test::mask;
using test::run_and_count;

constexpr PuschUci kNoUci = {0, 0, 0, 9, 6, 6, 3};
constexpr PuschUci kAckAndCsi = {2, 4, 0, 9, 6, 6, 3};  // the usual UCI of the cell
constexpr PuschUci kPolar = {20, 40, 0, 9, 6, 6, 3};    // 60 bits: the limit of phy.md 5.4 is 64

PuschPdu pdu_of(uint16_t n_rb, uint8_t qam_order, const PuschUci& uci) {
  return make_pdu({.n_rb = n_rb,
                   .qam_order = qam_order,
                   .code_rate_x10240 = static_cast<uint16_t>(qam_order == 8 ? 9480 : 1570),
                   .uci = uci,
                   .carrier_n_rb = 106});
}

ResourceGrid received_grid(const PuschPdu& pdu, size_t n_rx) {
  std::mt19937_64 random(1);
  const test::SentPusch sent = test::transmit(kCell40, 8, pdu, test::random_tb(random, pdu),
                                              test::random_uci(random, pdu.uci));
  std::vector<test::Response> responses;
  for (size_t a = 0; a < n_rx; ++a) {
    responses.emplace_back(test::ChannelSpec{.paths = test::kTdlC300, .doppler_hz = 100},
                           sent.grid.n_subcarriers(), random);
  }
  ResourceGrid received(n_rx, kCell40.carrier_n_rb);
  test::receive(sent.grid, responses, 1e-3, random, received);
  return received;
}

// Steps 1 to 10 with the UCI.
void front_end(benchmark::State& state, uint16_t n_rb, uint8_t qam_order, size_t n_rx,
               const PuschUci& uci) {
  const PuschPdu pdu = pdu_of(n_rb, qam_order, uci);
  const ResourceGrid grid = received_grid(pdu, n_rx);
  PuschReceiver receiver(n_rx, test::kMaxRb);
  PuschReception reception(test::kMaxRb);
  PuschGrant grant;
  GSTACK_ASSERT(make_pusch_grant(kCell40, 8, pdu, grant));
  run_and_count(state, grant.n_re_total, [&] {
    receiver.receive(grid, pdu, grant, reception);
    benchmark::DoNotOptimize(reception.ul_sch().data());
    benchmark::ClobberMemory();
  });
  GSTACK_ASSERT(reception.crc.pusch.state == DetState::Present);
}
BENCHMARK_CAPTURE(front_end, 106rb_256qam, 106, 8, 1, kNoUci);
BENCHMARK_CAPTURE(front_end, 106rb_256qam_ack2_csi4, 106, 8, 1, kAckAndCsi);
BENCHMARK_CAPTURE(front_end, 106rb_256qam_ack20_csi40, 106, 8, 1, kPolar);
BENCHMARK_CAPTURE(front_end, 106rb_256qam_2rx, 106, 8, 2, kNoUci);
BENCHMARK_CAPTURE(front_end, 51rb_256qam, 51, 8, 1, kNoUci);
BENCHMARK_CAPTURE(front_end, 4rb_qpsk, 4, 2, 1, kNoUci);
BENCHMARK_CAPTURE(front_end, 4rb_qpsk_ack2_csi4, 4, 2, 1, kAckAndCsi);

void grant(benchmark::State& state, const PuschUci& uci) {
  const PuschPdu pdu = pdu_of(106, 8, uci);
  PuschGrant out;
  run_and_count(state, 1, [&] {
    benchmark::DoNotOptimize(make_pusch_grant(kCell40, 8, pdu, out));
    benchmark::ClobberMemory();
  });
}
BENCHMARK_CAPTURE(grant, no_uci, kNoUci);
BENCHMARK_CAPTURE(grant, ack20_csi40, kPolar);

// Steps 11 and 12. Every call takes another process, and all soft buffers together exceed the last
// level cache several times. Arguments: rv, new_data.
void combine_slot(benchmark::State& state) {
  constexpr HarqBuffer::Limits kLimits = {.max_ue = 6, .max_ul_harq = 16, .max_carrier_n_rb = 106};
  constexpr uint32_t kProcesses = 96;
  test::HarqMemory memory(kLimits, kProcesses);
  PuschPdu pdu = pdu_of(106, 8, kNoUci);
  pdu.rv = static_cast<uint8_t>(state.range(0));
  PuschGrant grant;
  GSTACK_ASSERT(make_pusch_grant(kCell40, 8, pdu, grant));
  AlignedVector<int8_t> llr(grant.g_bits);
  for (size_t i = 0; i < llr.size(); ++i) {
    llr[i] = static_cast<int8_t>(i * 151 % 61);
  }
  std::vector<HarqRecord*> records;
  for (uint32_t i = 0; i < kProcesses; ++i) {
    pdu.rnti = static_cast<uint16_t>(i);
    records.push_back(memory.harq.record_for(pdu, grant));
    combine(grant, llr, *records.back());
  }
  size_t next = 0;
  run_and_count(state, grant.g_bits, [&] {
    HarqRecord& record = *records[next];
    next = (next + 1) % kProcesses;
    record.empty = state.range(1) != 0;
    combine(grant, llr, record);
    benchmark::ClobberMemory();
  });
}
BENCHMARK(combine_slot)->Args({0, 1})->Args({2, 0});

// Step 14 with the lookup of the record and the job: the largest TB of 20 MHz, all of it right.
void end_of_tb(benchmark::State& state) {
  test::HarqMemory memory({.max_ue = 32, .max_ul_harq = 16, .max_carrier_n_rb = 51}, 2);
  const PuschPdu pdu = pdu_of(51, 8, kNoUci);
  PuschGrant grant;
  GSTACK_ASSERT(make_pusch_grant(kCell40, 8, pdu, grant));
  std::mt19937_64 random(1);
  std::vector<uint8_t> tb = test::random_tb(random, pdu);
  const uint32_t crc24 = crc(CrcType::Crc24A, tb.data(), 8 * tb.size());
  for (const int shift : {16, 8, 0}) {
    tb.push_back(static_cast<uint8_t>(crc24 >> shift));
  }
  LdpcJob job{};
  CrcEntry entry{};
  run_and_count(state, static_cast<double>(tb.size()), [&] {
    GSTACK_ASSERT(memory.harq.accepts(pdu, grant));
    HarqRecord* const record = memory.harq.record_for(pdu, grant);
    record->empty = false;
    std::copy(tb.begin(), tb.end(), record->tb.bytes().begin());
    describe_job(*record, job);
    for (LdpcCodeBlock& block : job.cbs) {
      block.status = CbStatus::Ok;
    }
    BufferRef ref{};
    GSTACK_ASSERT(conclude(job, *record, memory.harq, entry, ref));
    BufferPtr::adopt(ref).reset();
  });
}
BENCHMARK(end_of_tb);

}  // namespace
}  // namespace gstack::phy
