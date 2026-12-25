// l1-ul behind the front end, docs/phy.md 5.4 and 6.1: what it asks the iteration plan, when it
// raises a running limit, what becomes of code blocks that did not start, and the cases that come
// up too rarely in records_test.cpp.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <random>
#include <span>
#include <utility>
#include <vector>

#include "common/buffer/buffer_ptr.h"
#include "common/metrics/metrics.h"
#include "tests/common/rt_guard/require.h"
#include "tests/phy/backend/messages_from_vectors.h"
#include "tests/phy/processor_ul/uplink_rig.h"
#include "tests/phy/pusch/pusch_pdus.h"
#include "tests/phy/pusch/pusch_transmitter.h"

namespace gstack::phy {
namespace {

using test::kCell;
using test::RigOptions;
using test::SlotSignal;
using test::UplinkRig;
using Control = L1Control::Type;
using Type = PhyIndication::Type;
using Request = test::DelayedDecoder::Request;

// 20 MHz, 7D1S2U; slots 28 and 29 are the first UL slots.
class Cell : public UplinkRig {
 public:
  explicit Cell(const RigOptions& options = {})
      : UplinkRig(
            [] {
              ConfigRequest cell = backend::make_cell({.n_rb = 51, .offset_to_carrier = 5});
              cell.max_ue = 2;
              return cell;
            }(),
            options),
        signal_(cell()) {
    set_time(20, 0);
    start();
  }

  // 3 code blocks on the whole band.
  static PuschPdu wide_pusch(uint8_t harq_id, bool new_data = true, uint8_t rv = 0) {
    PuschPdu pdu = test::make_pdu({.n_rb = 51, .qam_order = 4, .code_rate_x10240 = 6'580});
    pdu.handle = 100 + harq_id;
    pdu.harq_id = harq_id;
    pdu.new_data = new_data;
    pdu.rv = rv;
    return pdu;
  }
  // The i-th of ten small ones side by side; every redundancy version alone is enough.
  static PuschPdu small_pusch(uint16_t i, bool new_data = true) {
    PuschPdu pdu = test::make_pdu({.start_vrb = static_cast<uint16_t>(5 * i),
                                   .n_rb = 5,
                                   .qam_order = 2,
                                   .code_rate_x10240 = 1'200});
    pdu.handle = 200U + i;
    pdu.rnti = static_cast<uint16_t>(0x4700 + i);
    pdu.new_data = new_data;
    return pdu;
  }
  // All TBs of a size are the same.
  static std::vector<uint8_t> tb_of(uint32_t n_bytes) {
    std::mt19937_64 random(n_bytes);
    PuschPdu pdu{};
    pdu.tb_size_bytes = n_bytes;
    return test::random_tb(random, pdu);
  }

  // All of these are sent, or all but their TBs; the request may ask for others.
  void put_on_air(int64_t slot, const std::vector<PuschPdu>& pdus, bool with_data = true) {
    signal_.clear();
    std::mt19937_64 random(1);
    for (const PuschPdu& pdu : pdus) {
      test::SentPusch sent =
          test::transmit(kCell, slot_point(slot).slot, pdu, tb_of(pdu.tb_size_bytes),
                         test::random_uci(random, pdu.uci));
      for (const test::SentElement& element : sent.elements) {
        if (!with_data && element.owner == test::Owner::ul_sch) {
          sent.grid.symbol(0, element.l)[element.k] = {};
        }
      }
      signal_.add(signal_.modulate(slot, sent.grid));
    }
    put_samples(slot, signal_.receive(25, static_cast<uint64_t>(slot)));
  }
  void ask(int64_t slot, const std::vector<PuschPdu>& pdus, uint16_t n_pucch = 0) {
    UlTtiRequest request = UplinkRig::request(slot);
    for (const PuschPdu& pdu : pdus) {
      request.pusch.push_back(pdu);
    }
    for (uint16_t i = 0; i < n_pucch; ++i) {
      PucchPdu pucch{};
      pucch.handle = 300U + i;
      pucch.rnti = static_cast<uint16_t>(0x4800 + i);
      pucch.bwp_start_crb = 5;
      pucch.bwp_size = 51;
      pucch.start_prb = static_cast<uint16_t>(i / 6);
      pucch.initial_cyclic_shift = static_cast<uint8_t>(2 * (i % 6));
      pucch.n_rb = 1;
      pucch.n_symbols = 1;
      pucch.start_symbol = 13;
      pucch.sr_bits = 1;
      request.pucch.push_back(pucch);
    }
    write(request);
  }
  // The samples of the slot arrive so late, and l1-ul does what it can.
  std::vector<PhyIndication> receive(int64_t slot, int64_t delay_us = 0, uint32_t lost = 0) {
    set_time(slot + 1, delay_us);
    tell_slot(slot, lost);
    return work();
  }
  std::vector<PhyIndication> finish(size_t job, size_t n_blocks = kMaxCb) {
    decoder().finish(job, n_blocks);
    return work();
  }
  // What L1 has to say now. The TBs are compared, and their blocks go back.
  std::vector<PhyIndication> work() {
    run();
    std::vector<PhyIndication> result = take_ul();
    for (const PhyIndication& x : result) {
      if (x.type == PhyIndication::Type::RxData) {
        const BufferPtr tb = BufferPtr::adopt(x.rx_data.tb);
        const std::vector<uint8_t> sent = tb_of(x.rx_data.tb.len);
        EXPECT_TRUE(std::equal(tb.bytes().begin(), tb.bytes().end(), sent.begin(), sent.end()));
      }
    }
    return result;
  }
  // Every record goes, and the decoder is empty.
  void stop() {
    control(Control::Stop);
    static_cast<void>(work());
    while (!decoder().jobs().empty()) {
      const std::vector<PhyIndication> result = finish(0);
      ASSERT_EQ(result.size(), 1U);
      EXPECT_EQ(result[0].crc.pusch.state, DetState::NotProcessed);
    }
    EXPECT_EQ(take_answers(), std::vector<Control>{Control::Stop});
    EXPECT_EQ(used_blocks(), 0U);
  }

 private:
  SlotSignal signal_;
};

std::vector<Type> types_of(const std::vector<PhyIndication>& indications) {
  std::vector<Type> types;
  types.reserve(indications.size());
  for (const PhyIndication& x : indications) {
    types.push_back(x.type);
  }
  return types;
}
// The bytes are compared in Cell::work().
void expect_tb(const PhyIndication& data, const PuschPdu& pdu) {
  ASSERT_EQ(data.type, Type::RxData);
  EXPECT_EQ(data.rx_data.handle, pdu.handle);
  EXPECT_EQ(data.rx_data.rnti, pdu.rnti);
  EXPECT_EQ(data.rx_data.harq_id, pdu.harq_id);
  EXPECT_EQ(data.rx_data.tb.len, pdu.tb_size_bytes);
}

// --- The joint plan ------------------------------------------------------------------------------

double us(uint64_t ns) { return static_cast<double>(ns) / 1'000; }

// (500 + 0.45 * G + 0.2 * C * N_cb) cycles at 2.1 GHz, docs/phy.md 5.4.
double recovery(const PuschPdu& pdu) {
  PuschGrant grant;
  EXPECT_TRUE(make_pusch_grant(kCell, 8, pdu, grant));
  const double clear =
      pdu.new_data ? 0.2 * grant.segmentation.n_blocks * grant.segmentation.n_cb : 0;
  return (500 + 0.45 * grant.g_bits + clear) / 2'100;
}

// Every TB can start behind its own rate dematching, the first one included.
TEST(UlDecoding, PlansBothSlotsWhenTheNextRequestIsHere) {
  Cell cell;
  const PuschPdu a = Cell::small_pusch(0);
  const PuschPdu b = Cell::small_pusch(1);
  const PuschPdu silent = Cell::small_pusch(2);
  const PuschPdu wide = Cell::wide_pusch(3);
  PuschPdu wrong = Cell::small_pusch(4);
  wrong.qam_order = 3;
  cell.ask(28, {a, silent, b});
  cell.ask(29, {wrong, wide}, 7);
  cell.put_on_air(28, {a, b});
  EXPECT_EQ(types_of(cell.receive(28, 120)), std::vector<Type>{Type::Crc}) << "of the silent one";
  std::vector<Request> requests = cell.decoder().take_requests();
  ASSERT_EQ(requests.size(), 1U) << "everything fits";
  EXPECT_FALSE(requests[0].alone);
  ASSERT_EQ(requests[0].slots.size(), 2U);
  const UlPlanSlot& first = requests[0].slots[0];
  const UlPlanSlot& second = requests[0].slots[1];
  // T(k*) - 180 - 75 us with k* = u + 5; slot 29 begins at 14.5 ms.
  EXPECT_DOUBLE_EQ(us(first.deadline_ns), 33 * 500 - 255);
  EXPECT_DOUBLE_EQ(us(second.deadline_ns), 34 * 500 - 255);
  EXPECT_EQ(first.accepted, 0b11);
  EXPECT_EQ(second.accepted, 0b1);
  ASSERT_EQ(first.tbs.size(), 2U) << "the silent one takes no time";
  ASSERT_EQ(second.tbs.size(), 1U) << "an invalid one takes no time";
  const double now = 14'500 + 120;
  EXPECT_NEAR(us(first.tbs[0].ready_ns), now + recovery(a), 0.1);
  EXPECT_NEAR(us(first.tbs[1].ready_ns), now + recovery(a) + recovery(b), 0.1);
  EXPECT_EQ(second.tbs[0].n_cb, 3);
  // At once after the slot: 5 us of OFDM, the wake-up, 7 PUCCHs, half of 80 us.
  EXPECT_NEAR(us(second.tbs[0].ready_ns), 15'000 + 5 + 37 + 70 + 40 + recovery(wide), 0.1);
  // The calendar takes the latest arrival.
  ASSERT_EQ(requests[0].windows.l1_ul.size(), 1U);
  EXPECT_NEAR(us(requests[0].windows.l1_ul[0].begin_ns), 15'000 + 150 + 5 + 37, 0.1);
  EXPECT_NEAR(us(requests[0].windows.l1_ul[0].end_ns),
              15'000 + 150 + 5 + 37 + 70 + 40 + recovery(wide), 0.1);
  EXPECT_EQ(requests[0].windows.l1_rx.size(), 14U);

  // The jobs carry the deadline without the margin of the plan.
  ASSERT_EQ(cell.decoder().jobs().size(), 2U);
  EXPECT_DOUBLE_EQ(us(cell.decoder().jobs()[0]->deadline_ns), 33 * 500 - 180);
  EXPECT_EQ(cell.decoder().jobs()[0]->iteration_limit.load(), 8);
  expect_tb(cell.finish(0).back(), a);
  expect_tb(cell.finish(0).back(), b);
}

// docs/phy.md 5.4: a late or missing request gets nothing, and what comes later changes nothing.
TEST(UlDecoding, PlansAloneWithoutTheNextRequest) {
  for (const bool comes_late : {false, true}) {
    SCOPED_TRACE(comes_late ? "late" : "never");
    Cell cell;
    const PuschPdu pdu = Cell::small_pusch(0);
    cell.ask(28, {pdu});
    cell.put_on_air(28, {pdu});
    EXPECT_TRUE(cell.receive(28).empty());
    std::vector<Request> requests = cell.decoder().take_requests();
    ASSERT_EQ(requests.size(), 1U);
    EXPECT_EQ(requests[0].slots.size(), 1U);
    EXPECT_TRUE(requests[0].windows.l1_ul.empty());
    EXPECT_TRUE(requests[0].windows.l1_rx.empty());
    if (comes_late) {
      cell.ask(29, {Cell::wide_pusch(1)});
      const std::vector<PhyIndication> closed = cell.work();
      ASSERT_EQ(closed.size(), 1U);
      EXPECT_EQ(closed[0].crc.pusch.state, DetState::NotProcessed);
      EXPECT_TRUE(cell.decoder().take_requests().empty());
    }
    expect_tb(cell.finish(0).back(), pdu);
  }
}

// So many iterations fit with one, and so many with two slots; with more for a slot that is alone.
struct Capacity {
  int alone, together, raised;
  bool operator()(std::span<const UlPlanSlot> slots, bool is_alone) const {
    const int limit = is_alone ? raised : slots.size() == 1 ? alone : together;
    return std::ranges::all_of(slots, [&](const UlPlanSlot& slot) { return slot.limit <= limit; });
  }
};

// The request of the next slot was here, but its samples are lost: its windows go away first, and
// then the running slot gets its time.
TEST(UlDecoding, RaisesTheLimitWhenTheNextSlotIsLost) {
  const metrics::Counter& capped = metrics::counter("ldpc_iter_capped");
  Cell cell;
  cell.decoder().set_fits(Capacity{.alone = 8, .together = 5, .raised = 7});
  const PuschPdu a = Cell::small_pusch(0);
  const PuschPdu b = Cell::small_pusch(1);
  cell.ask(28, {a, b});
  cell.ask(29, {Cell::wide_pusch(2)});
  cell.put_on_air(28, {a, b});
  EXPECT_TRUE(cell.receive(28).empty());
  ASSERT_EQ(cell.decoder().jobs().size(), 2U);
  for (const LdpcJob* const job : cell.decoder().jobs()) {
    EXPECT_EQ(job->iteration_limit.load(), 5);
  }
  cell.decoder().take_requests();
  // One of the TBs ends: the slot is alone, but the next one is still to come.
  const uint64_t capped_before = capped.value();
  EXPECT_EQ(cell.finish(0).size(), 2U);
  EXPECT_EQ(capped.value(), capped_before + 1);
  EXPECT_TRUE(cell.decoder().take_requests().empty());
  EXPECT_EQ(cell.decoder().jobs()[0]->iteration_limit.load(), 5);
  EXPECT_FALSE(cell.decoder().windows().l1_ul.empty());

  const std::vector<PhyIndication> lost = cell.receive(29, 80, 700);
  ASSERT_EQ(lost.size(), 1U);
  EXPECT_EQ(lost[0].crc.pusch.state, DetState::NotProcessed);
  const std::vector<Request> requests = cell.decoder().take_requests();
  ASSERT_EQ(requests.size(), 3U) << "6, 7 and 8";
  for (const Request& request : requests) {
    EXPECT_TRUE(request.alone);
    EXPECT_TRUE(request.windows.l1_ul.empty() && request.windows.l1_rx.empty());
    ASSERT_EQ(request.slots.size(), 1U);
    ASSERT_EQ(request.slots[0].tbs.size(), 1U);
    EXPECT_EQ(request.slots[0].tbs[0].n_cb, 1);
    EXPECT_NEAR(us(request.slots[0].tbs[0].ready_ns), 15'080, 0.1);
    EXPECT_DOUBLE_EQ(us(request.slots[0].deadline_ns), 33 * 500 - 255);
  }
  EXPECT_EQ(cell.decoder().jobs()[0]->iteration_limit.load(), 7);
  expect_tb(cell.finish(0).back(), b);
}

// Also if it is there and turns out to be empty, or finds no grid.
TEST(UlDecoding, RaisesTheLimitWhenTheNextSlotHasNothingToDecode) {
  for (const bool has_grid : {true, false}) {
    SCOPED_TRACE(has_grid ? "silent UE" : "no grid");
    Cell cell;
    cell.decoder().set_fits(Capacity{.alone = 8, .together = 6, .raised = 8});
    const PuschPdu pdu = Cell::small_pusch(0);
    cell.ask(28, {pdu});
    cell.ask(29, {Cell::wide_pusch(2)});
    cell.put_on_air(28, {pdu});
    cell.put_on_air(29, {});
    cell.receive(28);
    EXPECT_EQ(cell.decoder().jobs()[0]->iteration_limit.load(), 6);
    std::vector<uint8_t> grids;
    for (uint8_t grid = 0; !has_grid && cell.rings.grid_free.try_pop(grid);) {
      grids.push_back(grid);
    }
    const std::vector<PhyIndication> closed = cell.receive(29);
    ASSERT_EQ(closed.size(), 1U);
    EXPECT_EQ(closed[0].crc.pusch.state, has_grid ? DetState::Dtx : DetState::NotProcessed);
    EXPECT_EQ(cell.decoder().jobs()[0]->iteration_limit.load(), 8);
    EXPECT_TRUE(cell.decoder().windows().l1_ul.empty());
    EXPECT_TRUE(cell.decoder().windows().l1_rx.empty());
    expect_tb(cell.finish(0).back(), pdu);
  }
}

// A late request for another slot says nothing about the one for which the plan has left time.
TEST(UlDecoding, KeepsTheTimeOfTheNextSlotWhenAnotherOneIsLate) {
  Cell cell;
  cell.decoder().set_fits(Capacity{.alone = 8, .together = 5, .raised = 7});
  const PuschPdu pdu = Cell::small_pusch(0);
  cell.ask(28, {pdu});
  cell.ask(29, {Cell::wide_pusch(1)});
  cell.put_on_air(28, {pdu});
  EXPECT_TRUE(cell.receive(28).empty());
  cell.decoder().take_requests();
  cell.ask(27, {Cell::small_pusch(2)});
  EXPECT_EQ(types_of(cell.work()), std::vector<Type>{Type::Crc});
  EXPECT_TRUE(cell.decoder().take_requests().empty());
  EXPECT_EQ(cell.decoder().jobs()[0]->iteration_limit.load(), 5);
  EXPECT_FALSE(cell.decoder().windows().l1_ul.empty());
  expect_tb(cell.finish(0).back(), pdu);
}

// Only what is still to be decoded takes time: not the code blocks that are done, and not a TB that
// was cancelled and has not ended yet.
TEST(UlDecoding, RaisesTheLimitByTheWorkThatIsLeft) {
  Cell cell;
  cell.decoder().set_fits(Capacity{.alone = 5, .together = 5, .raised = 7});
  const PuschPdu wide = test::make_pdu({.n_rb = 36, .qam_order = 4, .code_rate_x10240 = 6'580});
  const PuschPdu released = Cell::small_pusch(8);
  cell.ask(28, {wide, released});
  UlTtiRequest request = UplinkRig::request(29);
  request.harq_release.push_back(
      {.rnti = released.rnti, .harq_mask = static_cast<uint16_t>(1U << released.harq_id)});
  cell.write(request);
  cell.put_on_air(28, {wide, released});
  cell.put_on_air(29, {});
  cell.receive(28);
  ASSERT_EQ(cell.decoder().jobs().size(), 2U);
  LdpcJob& job = *cell.decoder().jobs()[0];
  ASSERT_GT(job.cbs.size(), 1U);
  job.cbs_left.store(1);
  cell.decoder().take_requests();
  EXPECT_TRUE(cell.receive(29).empty());
  const std::vector<Request> requests = cell.decoder().take_requests();
  ASSERT_FALSE(requests.empty());
  for (const Request& x : requests) {
    ASSERT_EQ(x.slots.size(), 1U);
    ASSERT_EQ(x.slots[0].tbs.size(), 1U);
    EXPECT_EQ(x.slots[0].tbs[0].n_cb, 1);
  }
  EXPECT_EQ(job.iteration_limit.load(), 7);
  EXPECT_EQ(cell.decoder().jobs()[1]->iteration_limit.load(), 5);
  const std::vector<PhyIndication> closed = cell.finish(1);
  ASSERT_EQ(closed.size(), 1U);
  EXPECT_EQ(closed[0].crc.pusch.state, DetState::NotProcessed);
  expect_tb(cell.finish(0).back(), wide);
}

// l1-rx looks for the preambles of the slot while l1-ul receives it, if no samples are lost.
TEST(UlDecoding, LeavesTimeForThePrachOfTheSlot) {
  for (const uint32_t lost : {0U, 1U}) {
    SCOPED_TRACE(testing::Message() << lost << " samples lost");
    Cell cell;
    UlTtiRequest request = UplinkRig::request(28);
    request.prach.resize(1);
    cell.write(request);
    cell.receive(28, 120, lost);
    const UlBusyWindows& windows = cell.decoder().windows();
    EXPECT_TRUE(windows.l1_ul.empty());
    ASSERT_EQ(windows.l1_rx.size(), lost == 0 ? 1U : 0U);
    if (lost == 0) {
      EXPECT_NEAR(us(windows.l1_rx[0].begin_ns), 14'620, 0.1);
      EXPECT_NEAR(us(windows.l1_rx[0].end_ns), 14'620 + 75, 0.1);
    }
  }
}

// The slot in front is done early: the one behind it gets the rest, however many TBs it has.
TEST(UlDecoding, RaisesTheLimitWhenTheSlotInFrontIsDone) {
  Cell cell;
  cell.decoder().set_fits(Capacity{.alone = 5, .together = 5, .raised = 7});
  const PuschPdu front = Cell::wide_pusch(0);
  const PuschPdu a = Cell::small_pusch(1);
  const PuschPdu b = Cell::small_pusch(2);
  cell.ask(28, {front});
  cell.ask(29, {a, b});
  cell.put_on_air(28, {front});
  cell.put_on_air(29, {a, b});
  cell.receive(28);
  cell.receive(29);
  ASSERT_EQ(cell.decoder().jobs().size(), 3U);
  EXPECT_EQ(cell.decoder().jobs()[1]->iteration_limit.load(), 5);
  cell.decoder().take_requests();
  // A TB of the slot behind ends first; that changes nothing.
  expect_tb(cell.finish(1).back(), a);
  EXPECT_TRUE(cell.decoder().take_requests().empty());
  expect_tb(cell.finish(0).back(), front);
  EXPECT_EQ(cell.decoder().jobs()[0]->iteration_limit.load(), 7);
  expect_tb(cell.finish(0).back(), b);
  EXPECT_GT(cell.decoder().reports(), 0U);
}

// --- Deadlines -----------------------------------------------------------------------------------

// docs/phy.md 5.4, rule 5: code blocks that did not start are reported with deadline_hit, and the
// next transmission decodes only those. A Crc that is later than pusch_due is written all the same.
TEST(UlDecoding, DecodesOnlyWhatIsMissing) {
  const metrics::Counter& hits = metrics::counter("deadline_hit");
  const uint64_t hits_before = hits.value();
  Cell cell;
  const PuschPdu first = Cell::wide_pusch(5);
  cell.ask(28, {first});
  cell.put_on_air(28, {first});
  cell.receive(28);
  ASSERT_EQ(cell.decoder().jobs()[0]->cbs.size(), 3U);
  cell.set_time(34, 100);  // the due tick was 33
  std::vector<PhyIndication> result = cell.finish(0, 2);
  ASSERT_EQ(types_of(result), std::vector<Type>{Type::Crc});
  EXPECT_EQ(result[0].slot, slot_point(28));
  EXPECT_EQ(result[0].crc.pusch.state, DetState::Present);
  EXPECT_FALSE(result[0].crc.tb_ok);
  EXPECT_TRUE(result[0].crc.deadline_hit);
  EXPECT_EQ(result[0].crc.n_cb, 3);
  EXPECT_EQ(result[0].crc.cb_ok_mask, 0b011);
  EXPECT_EQ(hits.value(), hits_before + 1);
  EXPECT_EQ(cell.used_blocks(), 1U);

  const PuschPdu again = Cell::wide_pusch(5, false, 2);
  cell.set_time(36, 0);
  cell.ask(38, {again});
  cell.put_on_air(38, {again});
  cell.receive(38);
  ASSERT_EQ(cell.decoder().jobs().size(), 1U);
  EXPECT_EQ(cell.decoder().jobs()[0]->cbs.size(), 1U);
  EXPECT_EQ(cell.decoder().take_requests().back().slots[0].tbs[0].n_cb, 1);
  cell.set_time(50, 0);
  result = cell.finish(0);
  ASSERT_EQ(types_of(result), (std::vector<Type>{Type::Crc, Type::RxData}));
  EXPECT_TRUE(result[0].crc.tb_ok);
  EXPECT_FALSE(result[0].crc.deadline_hit);
  EXPECT_EQ(result[0].crc.cb_ok_mask, 0b111);
  expect_tb(result[1], first);
}

// docs/platform.md 7.2: a result behind the tick that needs it is counted, as the histogram of the
// margins has no negative values.
TEST(UlDecoding, CountsResultsBehindTheirDueTick) {
  const metrics::Counter& missed = metrics::counter("ul_due_missed");
  const uint64_t before = missed.value();
  Cell cell;
  const std::vector<PuschPdu> pdus = {Cell::small_pusch(0), Cell::small_pusch(1),
                                      Cell::small_pusch(2)};
  cell.ask(28, pdus);
  cell.put_on_air(28, pdus);
  cell.receive(28);
  expect_tb(cell.finish(0).back(), pdus[0]);
  cell.set_time(33, 0);
  expect_tb(cell.finish(0).back(), pdus[1]);
  EXPECT_EQ(missed.value(), before);
  cell.set_time(33, 1);
  expect_tb(cell.finish(0).back(), pdus[2]);
  EXPECT_EQ(missed.value(), before + 1);
}

// A TB that the plan does not accept, or that finds no place in the decoder, keeps its LLRs.
TEST(UlDecoding, ReportsTbsThatAreNotDecoded) {
  for (const bool by_plan : {true, false}) {
    SCOPED_TRACE(by_plan ? "plan" : "decoder");
    Cell cell;
    const std::vector<PuschPdu> pdus = {Cell::small_pusch(0), Cell::small_pusch(1)};
    if (by_plan) {  // only the first one, the more important one, fits
      cell.decoder().set_fits(
          [](std::span<const UlPlanSlot> slots, bool) { return (slots[0].accepted & 0b10) == 0; });
    }
    cell.ask(28, pdus);
    cell.put_on_air(28, pdus);
    cell.decoder().refuse(by_plan ? 0 : 1);
    const std::vector<PhyIndication> result = cell.receive(28);
    ASSERT_EQ(types_of(result), std::vector<Type>{Type::Crc});
    const PuschPdu& refused = pdus.at(by_plan ? 1 : 0);
    EXPECT_EQ(result[0].crc.handle, refused.handle);
    EXPECT_EQ(result[0].crc.pusch.state, DetState::Present);
    EXPECT_TRUE(result[0].crc.deadline_hit);
    expect_tb(cell.finish(0).back(), pdus.at(by_plan ? 0 : 1));
    // Nothing arrives but the DM-RS of the retransmission: the LLRs were kept.
    cell.decoder().set_fits({});
    PuschPdu again = refused;
    again.new_data = false;
    cell.set_time(36, 0);
    cell.ask(38, {again});
    cell.put_on_air(38, {again});
    cell.receive(38);
    expect_tb(cell.finish(0).back(), refused);
  }
}

// docs/phy.md 5.4: kMaxLdpcJobs, 32. What comes on top is not decoded.
TEST(UlDecoding, HasPlaceFor32Jobs) {
  Cell cell({.max_ue = 4});
  const metrics::Counter& rejected = metrics::counter("pool_reject");
  const uint64_t before = rejected.value();
  const auto pusch_list = [](uint8_t harq_id) {
    std::vector<PuschPdu> pdus;
    for (uint16_t i = 0; i < kMaxPusch; ++i) {
      pdus.push_back(Cell::small_pusch(i));
      pdus.back().harq_id = harq_id;
    }
    return pdus;
  };
  uint8_t harq_id = 0;
  for (const int64_t period : {20, 30, 40}) {
    cell.set_time(period + 6, 0);
    for (const int64_t slot : {period + 8, period + 9}) {
      cell.ask(slot, pusch_list(harq_id++));
      cell.put_on_air(slot, pusch_list(0));
    }
    std::vector<PhyIndication> result = cell.receive(period + 8);
    EXPECT_EQ(result.size(), period == 40 ? kMaxPusch : 0U);
    for (const PhyIndication& x : result) {
      EXPECT_TRUE(x.crc.deadline_hit);
    }
    if (period == 40) {
      EXPECT_EQ(rejected.value(), before + kMaxPusch);
      // A place is free again as soon as l1-ul has seen the end of a job.
      EXPECT_EQ(cell.finish(5).size(), 2U);
    }
    result = cell.receive(period + 9);
    EXPECT_EQ(result.size(), period == 40 ? kMaxPusch - 1 : 0U);
  }
  EXPECT_EQ(cell.decoder().jobs().size(), kMaxLdpcJobs);
  cell.stop();
}

// --- Records that the table does not name --------------------------------------------------------

// Only the first PUSCH that names a process gets it, whatever the NDI of both. The second one, new
// data or not, must not touch the record that the first one continues.
TEST(UlDecoding, ProcessTwiceInOneRequest) {
  for (int row = 0; row < 8; ++row) {
    const bool first_new = (row & 1) != 0;
    const bool second_new = (row & 2) != 0;
    const bool has_record = (row & 4) != 0;  // from an earlier slot
    SCOPED_TRACE(testing::Message() << "first new " << first_new << ", second new " << second_new
                                    << ", record " << has_record);
    Cell cell;
    PuschPdu first = Cell::small_pusch(0);
    first.uci.harq_bits = 2;
    if (has_record) {
      cell.ask(28, {first});
      cell.put_on_air(28, {first});
      cell.receive(28);
      EXPECT_EQ(cell.finish(0, 0).size(), 1U);
    }
    first.new_data = first_new;
    PuschPdu second = first;
    second.handle = 999;
    second.new_data = second_new;
    cell.set_time(36, 0);
    cell.ask(38, {first, second});
    cell.ask(39, {second, first});
    // Without data of its own the retransmission needs the LLRs that are there.
    cell.put_on_air(38, {first}, !has_record || first_new);
    const std::vector<PhyIndication> result = cell.receive(38);
    ASSERT_EQ(types_of(result), (std::vector<Type>{Type::Uci, Type::Error, Type::Uci, Type::Crc}));
    EXPECT_EQ(result[0].uci.handle, first.handle);
    EXPECT_EQ(result[0].uci.harq.detection.state, DetState::Present);
    EXPECT_EQ(result[1].error.code, ErrorCode::InvalidPdu);
    EXPECT_EQ(result[1].error.pdu_type, PduType::Pusch);
    EXPECT_EQ(result[1].error.pdu, 999U);
    EXPECT_EQ(result[2].uci.handle, 999U);
    EXPECT_EQ(result[2].uci.harq.detection.state, DetState::NotProcessed);
    EXPECT_EQ(result[3].crc.handle, 999U);
    EXPECT_EQ(result[3].crc.pusch.state, DetState::NotProcessed);
    // Nor does the plan leave time for it in the next slot.
    const std::vector<Request> requests = cell.decoder().take_requests();
    EXPECT_EQ(requests.back().slots[1].tbs.size(), 1U);
    ASSERT_EQ(cell.decoder().jobs().size(), 1U);
    expect_tb(cell.finish(0).back(), first);
    cell.stop();
  }
}

// The new TB of an invalid PUSCH was sent all the same, so the LLRs of the old one must not be
// combined with its retransmission.
TEST(UlDecoding, InvalidPuschWithANewTbEndsTheOldOne) {
  Cell cell;
  const PuschPdu old = Cell::small_pusch(0);
  cell.ask(28, {old});
  cell.put_on_air(28, {old});
  cell.receive(28);
  EXPECT_EQ(cell.finish(0, 0).size(), 1U);
  EXPECT_EQ(cell.used_blocks(), 1U);

  PuschPdu invalid = old;
  invalid.qam_order = 3;
  cell.set_time(36, 0);
  cell.ask(38, {invalid});
  std::vector<PhyIndication> result = cell.receive(38);
  ASSERT_EQ(types_of(result), (std::vector<Type>{Type::Error, Type::Crc}));
  EXPECT_EQ(result[0].error.code, ErrorCode::InvalidPdu);
  EXPECT_EQ(result[1].crc.pusch.state, DetState::NotProcessed);
  EXPECT_EQ(cell.used_blocks(), 0U);

  // Of the retransmission only the DM-RS arrive: the old LLRs alone would be enough for the old TB.
  PuschPdu again = old;
  again.new_data = false;
  cell.set_time(46, 0);
  cell.ask(48, {again});
  cell.put_on_air(48, {again}, false);
  EXPECT_TRUE(cell.receive(48).empty());
  result = cell.finish(0);
  ASSERT_EQ(types_of(result), std::vector<Type>{Type::Crc});
  EXPECT_FALSE(result[0].crc.tb_ok);
  cell.stop();
}

// More processes than open() was told about: the TB is not decoded, and nothing else happens.
TEST(UlDecoding, SurvivesWithoutASoftBuffer) {
  Cell cell({.max_ue = 1});  // 16 processes, and 16 records for those that were detached
  const metrics::Counter& exhausted = metrics::counter("ul_soft_buffer_exhausted");
  const uint64_t before = exhausted.value();
  uint16_t rnti = 0x5000;
  size_t closed = 0;
  constexpr std::array<int64_t, 5> kSlots = {28, 38, 48, 58, 68};
  for (const int64_t slot : kSlots) {
    std::vector<PuschPdu> pdus;
    for (uint16_t i = 0; i < kMaxPusch; ++i) {
      pdus.push_back(Cell::small_pusch(i));
      pdus.back().rnti = rnti++;
    }
    cell.set_time(slot - 2, 0);
    cell.ask(slot, pdus);
    cell.put_on_air(slot, pdus);
    for (const PhyIndication& x : cell.receive(slot)) {
      ASSERT_EQ(x.type, Type::Crc);
      EXPECT_EQ(x.crc.pusch.state, DetState::NotProcessed);
      EXPECT_FALSE(x.crc.tb_ok);
      EXPECT_FALSE(x.crc.deadline_hit);
      ++closed;
    }
    while (!cell.decoder().jobs().empty()) {
      EXPECT_EQ(cell.finish(0, 0).size(), 1U);
    }
  }
  EXPECT_EQ(closed, 5 * kMaxPusch - 32);
  EXPECT_EQ(exhausted.value(), before + closed);
  cell.stop();
}

// Outside the UL symbols of the slot there is nothing in the grid.
TEST(UlDecoding, RefusesPdusOutsideTheUplink) {
  Cell cell;
  UlTtiRequest request = UplinkRig::request(27);  // symbols 10 to 13
  request.pusch.push_back(Cell::small_pusch(0));
  PuschPdu inside = test::make_pdu({.n_rb = 5,
                                    .qam_order = 2,
                                    .code_rate_x10240 = 3'000,
                                    .start_symbol = 10,
                                    .n_symbols = 4,
                                    .dmrs_symbol_mask = test::mask({10})});
  request.pusch.push_back(inside);
  PucchPdu pucch{};
  pucch.handle = 1;
  pucch.bwp_start_crb = 5;
  pucch.bwp_size = 51;
  pucch.n_rb = 1;
  pucch.sr_bits = 1;
  pucch.n_symbols = 2;
  for (const uint8_t start : {uint8_t{9}, uint8_t{10}}) {
    pucch.start_symbol = start;
    request.pucch.push_back(pucch);
  }
  cell.write(request);
  const std::vector<PhyIndication> result = cell.receive(27);
  ASSERT_EQ(types_of(result), (std::vector<Type>{Type::Error, Type::Uci, Type::Uci, Type::Error,
                                                 Type::Crc, Type::Crc}));
  EXPECT_EQ(result[0].error.pdu_type, PduType::Pucch);
  EXPECT_EQ(result[1].uci.sr.detection.state, DetState::NotProcessed);
  EXPECT_NE(result[2].uci.sr.detection.state, DetState::NotProcessed);
  EXPECT_EQ(result[3].error.pdu_type, PduType::Pusch);
  EXPECT_EQ(result[4].crc.pusch.state, DetState::NotProcessed);
  EXPECT_NE(result[5].crc.pusch.state, DetState::NotProcessed);
  cell.stop();
}

// The grids go around while their TBs are decoded.
TEST(UlDecoding, GivesTheGridBackBeforeTheDecoder) {
  Cell cell;
  const PuschPdu pdu = Cell::small_pusch(0);
  cell.ask(28, {pdu});
  cell.put_on_air(28, {pdu});
  cell.receive(28);
  EXPECT_EQ(cell.decoder().jobs().size(), 1U);
  EXPECT_EQ(cell.rings.grid_free.size(), size_t{kUlGrids});
  cell.stop();
}

// --- Stepped mode --------------------------------------------------------------------------------

// docs/phy.md 6.5: the Step comes back when all decoding has ended.
TEST(UlDecoding, StepWaitsForTheDecoder) {
  Cell cell({.realtime = false});
  const PuschPdu pdu = Cell::small_pusch(0);
  cell.ask(28, {pdu});
  cell.put_on_air(28, {pdu});
  EXPECT_TRUE(cell.receive(28).empty());
  EXPECT_TRUE(cell.decoder().jobs().empty());
  cell.control(Control::Step);
  EXPECT_TRUE(cell.work().empty());
  EXPECT_EQ(cell.decoder().jobs().size(), 1U);
  EXPECT_TRUE(cell.take_answers().empty());
  expect_tb(cell.finish(0).back(), pdu);
  EXPECT_EQ(cell.take_answers(), std::vector<Control>{Control::Step});
}

}  // namespace
}  // namespace gstack::phy
