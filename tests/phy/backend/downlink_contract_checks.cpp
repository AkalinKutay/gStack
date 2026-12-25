// The contract row of docs/phy.md 8.2, as far as it needs no UL: control requests and everything
// that L2 can do wrong in the DL (docs/phy.md 6.1, 6.4, 6.5).

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "tests/phy/backend/checks.h"
#include "tests/phy/backend/downlink_cell.h"
#include "tests/phy/backend/messages_from_vectors.h"

namespace gstack::phy::backend {
namespace {

using Control = PhyControlRequest::Type;

constexpr BenchOptions kDownlinkOnly{.is_downlink_only = true};
constexpr int64_t kLead = 6;

void expect_state(const Bench& bench, const DownlinkCell& cell, int64_t first, int64_t last) {
  for (int64_t slot = first; slot <= last; ++slot) {
    if (dl_symbols(cell.config().tdd, slot) != 0) {
      expect_sent(bench, slot, cell.state(slot));
    }
  }
}

// --- Messages that are late or missing -----------------------------------------------------------

// Bench knows which slots have no message in time and wants one LateRequest for each of them.
void late_dl_messages(const L1Factory& factory) {
  const DownlinkCell cell("20mhz");
  constexpr int64_t kFrame = 1022 * kSlotsPerFrame;
  Bench bench(factory, cell.config(), kDownlinkOnly);
  bench.start(kFrame - kLead);
  // In every slot with a signal of its own, and in a special one.
  for (const int64_t slot : {0, 6, 7, 11, 12}) {
    bench.send_dl_in(kFrame + slot, Bench::kNever);
  }
  // These come one and three ticks too late, the second one together with the next message.
  cell.fill(bench, kFrame + 1);
  bench.send_dl_in(kFrame + 1, kFrame + 1 - 2);
  cell.fill(bench, kFrame + 10);
  bench.send_dl_in(kFrame + 10, kFrame + 10);
  bench.run_until(kFrame + 20);
  expect_state(bench, cell, kFrame - kLead, kFrame + 20);
}

// Messages that pile up before one step() are all in time. One is missing between the others: its
// slot is L1's, those behind it are not (docs/phy.md 6.4).
void several_slots_in_one_step(const L1Factory& factory) {
  const DownlinkCell cell("20mhz");
  constexpr int64_t kFrame = 1022 * kSlotsPerFrame;
  BenchOptions options = kDownlinkOnly;
  options.ticks_per_step = 4;
  Bench bench(factory, cell.config(), options);
  bench.start(kFrame - kLead);
  constexpr std::array<int64_t, 5> kFilled = {0, 1, 7, 11, 12};
  for (const int64_t slot : kFilled) {
    cell.fill(bench, kFrame + slot);
  }
  bench.send_dl_in(kFrame + 10, Bench::kNever);
  bench.run_until(kFrame + 13);
  for (const int64_t slot : kFilled) {
    expect_sent(bench, kFrame + slot, cell.grid(static_cast<uint32_t>(slot)));
  }
  expect_state(bench, cell, kFrame + 2, kFrame + 6);
  expect_sent(bench, kFrame + 10, cell.state(kFrame + 10));
}

// SfnOutOfSync for every message that L1 does not wait for, with the slot that it names; the slots
// themselves are not affected.
void messages_for_other_slots(const L1Factory& factory) {
  const DownlinkCell cell("20mhz");
  constexpr int64_t kFrame = 1022 * kSlotsPerFrame;
  Bench bench(factory, cell.config(), kDownlinkOnly);
  bench.start(kFrame - kLead);
  cell.fill(bench, kFrame + 1);
  cell.fill(bench, kFrame + 10);
  const std::vector<uint8_t> tb(100, uint8_t{0xA5});
  constexpr std::array<uint16_t, 1> kIndex = {0};
  const auto send = [&](int64_t tick, SlotPoint slot) {
    DlSlotRequest message;
    message.dl_tti.slot = message.ul_dci.slot = message.tx_data.slot = slot;
    bench.send_extra_dl(tick, message, tb, kIndex);
    bench.expect(
        {.message = MessageId::DlTti, .code = ErrorCode::SfnOutOfSync, .undefined_slot = slot});
  };
  const auto tick_of = [&](int64_t slot) { return slot - cell.config().dl_lead_slots - 1; };
  // The slot of a message that has been used, at once and later.
  send(tick_of(kFrame + 1), slot_point(kFrame + 1));
  send(tick_of(kFrame + 3), slot_point(kFrame + 1));
  // One that no tick has asked for yet: the next slot, and one whose message comes in its time.
  send(tick_of(kFrame + 4), slot_point(kFrame + 5));
  send(tick_of(kFrame + 4), slot_point(kFrame + 10));
  // Slot 8 of the period is an UL slot.
  send(tick_of(kFrame + 8), slot_point(kFrame + 8));
  // No slots at all.
  const SlotPoint now = slot_point(kFrame + 11);
  send(tick_of(kFrame + 11), {.hsfn = now.hsfn, .sfn = now.sfn, .slot = kSlotsPerFrame});
  send(tick_of(kFrame + 11), {.hsfn = now.hsfn, .sfn = kFrames, .slot = now.slot});
  send(tick_of(kFrame + 11), {.hsfn = kHyperFrames, .sfn = now.sfn, .slot = now.slot});
  bench.run_until(kFrame + 13);
  expect_sent(bench, kFrame + 1, cell.grid(1));
  expect_sent(bench, kFrame + 10, cell.grid(10));
  expect_state(bench, cell, kFrame + 2, kFrame + 7);
  expect_state(bench, cell, kFrame + 11, kFrame + 13);
}

// L2 must not send any before Start and behind Stop. Nothing of them may be left for a later slot.
void messages_outside_running(const L1Factory& factory) {
  const DownlinkCell cell("20mhz");
  constexpr int64_t kFrame = 1022 * kSlotsPerFrame;
  const std::vector<uint8_t> tb(100, uint8_t{0xA5});
  constexpr std::array<uint16_t, 1> kIndex = {0};
  Bench bench(factory, cell.config(), kDownlinkOnly);
  const auto send = [&](int64_t slot) {
    DlSlotRequest message;
    message.dl_tti.slot = message.ul_dci.slot = message.tx_data.slot = slot_point(slot);
    const int64_t tick = bench.next_tick();
    bench.send_extra_dl(tick, message, tb, kIndex);
    bench.expect({.slot = slot, .message = MessageId::DlTti, .code = ErrorCode::InvalidState});
    bench.run_until(tick);
  };
  send(kFrame);
  EXPECT_EQ(bench.control(Control::Config, cell.config()), ErrorCode::Ok);
  send(kFrame);
  bench.start(kFrame - kLead, false);
  bench.run_until(kFrame + 1);
  expect_state(bench, cell, kFrame - kLead, kFrame + 1);
  bench.stop();
  send(kFrame + 40);
  bench.start(kFrame + 40 - kLead);
  bench.run_until(kFrame + 40);
  expect_state(bench, cell, kFrame + 40 - kLead, kFrame + 40);
}

void nothing_before_step(const L1Factory& factory) {
  const DownlinkCell cell("20mhz");
  constexpr int64_t kFrame = 1022 * kSlotsPerFrame;
  BenchOptions options = kDownlinkOnly;
  options.pause_us = 20'000;
  Bench bench(factory, cell.config(), options);
  bench.start(kFrame - kLead);
  cell.fill(bench, kFrame);
  bench.run_until(kFrame + 1);
  expect_sent(bench, kFrame, cell.grid(0));
}

// SFN and hyperframe number begin again at 0, the sample time goes on.
void time_goes_on_behind_the_last_hyperframe(const L1Factory& factory) {
  const DownlinkCell cell("20mhz");
  constexpr int64_t kFrame = kSlotPointPeriod;
  Bench bench(factory, cell.config(), kDownlinkOnly);
  bench.start(kFrame - kLead);
  bench.send_dl_in(kFrame + 1, Bench::kNever);
  bench.run_until(kFrame + 13);
  expect_state(bench, cell, kFrame - kLead, kFrame + 13);
}

// --- MIB -----------------------------------------------------------------------------------------

void mib_of_l2(const L1Factory& factory) {
  const DownlinkCell cell("20mhz");
  constexpr int64_t kHyperFrame = kSlotsPerFrame * kFrames;
  const auto frame = [](int64_t sfn) { return kHyperFrame + sfn * kSlotsPerFrame; };
  Bench bench(factory, cell.config(), kDownlinkOnly);
  bench.start(frame(0) - kLead);
  const auto expect_invalid_ssb = [&](int64_t slot) {
    bench.expect({.slot = slot,
                  .message = MessageId::DlTti,
                  .code = ErrorCode::InvalidPdu,
                  .pdu_type = PduType::Ssb});
  };
  // The cell has the block with index 0, and only in slot 0. A MIB for another one does not count.
  bench.dl(frame(0)).dl_tti.ssb[0] = {.block_index = 1, .mib = cell.other_mib()};
  expect_invalid_ssb(frame(0));
  bench.dl(frame(0) + 1).dl_tti.ssb.push_back({.block_index = 0, .mib = cell.other_mib()});
  expect_invalid_ssb(frame(0) + 1);
  bench.run_until(frame(1));
  // The file has the second MIB from SFN 2 on.
  bench.set_mib(cell.other_mib());
  bench.run_until(frame(3));
  // One that does not describe this cell is not sent; the last good one goes on.
  bench.dl(frame(4)).dl_tti.ssb[0].mib = cell.other_mib() ^ 1U << 12;  // ssb-SubcarrierOffset
  expect_invalid_ssb(frame(4));
  bench.dl(frame(6)).dl_tti.ssb.clear();
  bench.expect({.slot = frame(6), .message = MessageId::DlTti, .code = ErrorCode::BchMissing});
  bench.run_until(frame(6) + 13);
  expect_state(bench, cell, frame(0) - kLead, frame(6) + 13);
}

void mib_without_messages(const L1Factory& factory) {
  const DownlinkCell cell("20mhz");
  constexpr int64_t kFrame = kSlotsPerFrame * kFrames;
  Bench bench(factory, cell.config(), kDownlinkOnly);
  bench.start(kFrame - kLead);
  bench.run_until(kFrame + kSlotsPerFrame);
  bench.set_mib(cell.other_mib());
  for (const int64_t sfn : {4, 6}) {
    bench.send_dl_in(kFrame + sfn * kSlotsPerFrame, Bench::kNever);
  }
  bench.run_until(kFrame + 6 * kSlotsPerFrame + 1);
  expect_state(bench, cell, kFrame - kLead, kFrame + 6 * kSlotsPerFrame + 1);
}

// --- Invalid PDUs, docs/phy.md 6.3 ---------------------------------------------------------------

constexpr int64_t kSlotOne = 1022 * kSlotsPerFrame + 1;
constexpr uint16_t kFirstRnti = 0x4610;  // of slot 1 in the file; PDSCH i has PRBs 6i to 6i + 5

// CCEs of the CORESET in slot 1: two symbols, not interleaved, three RBs each.
void clear_cces(Grid& grid, size_t first, size_t count) {
  clear(grid, 0, 2, 3 * first, 3 * (first + count));
}

void invalid_dl_pdus(const L1Factory& factory) {
  const DownlinkCell cell("20mhz");
  Bench bench(factory, cell.config(), kDownlinkOnly);
  bench.start(kSlotOne - 1 - kLead);
  cell.fill(bench, kSlotOne);
  DlSlotRequest& message = bench.dl(kSlotOne);
  Grid expected = cell.grid(1);
  const auto expect_invalid = [&](MessageId id, PduType type, uint16_t rnti, uint32_t pdu) {
    bench.expect({.slot = kSlotOne,
                  .message = id,
                  .code = ErrorCode::InvalidPdu,
                  .pdu_type = type,
                  .rnti = rnti,
                  .pdu = pdu});
  };

  // Another code rate: the TB size is no longer the one of TS 38.214 5.1.3.2.
  message.dl_tti.pdsch[2].code_rate_x10240 = 4'340;
  expect_invalid(MessageId::DlTti, PduType::Pdsch, kFirstRnti + 2, 2);
  clear(expected, 2, 14, 12, 18);
  // One DCI of a CORESET, then a CORESET as a whole.
  message.dl_tti.pdcch[0].dci[1].cce_index = 3;  // no multiple of the aggregation level
  expect_invalid(MessageId::DlTti, PduType::Pdcch, kFirstRnti + 1, 1);
  clear_cces(expected, 2, 2);
  PdcchPdu outside = message.dl_tti.pdcch[0];
  outside.n_symbols = 4;
  outside.dci.resize(2);
  message.dl_tti.pdcch.push_back(outside);
  expect_invalid(MessageId::DlTti, PduType::Pdcch, kFirstRnti, 256);
  expect_invalid(MessageId::DlTti, PduType::Pdcch, kFirstRnti + 1, 257);
  message.ul_dci.pdcch[0].dci[1].aggregation_level = 3;
  expect_invalid(MessageId::UlDci, PduType::Pdcch, kFirstRnti + 1, 1);
  clear_cces(expected, 12, 4);
  // Row 5 has 4 ports.
  CsiRsPdu csi_rs = cell.config().periodic_csi_rs[4].pdu;
  csi_rs.row = 5;
  message.dl_tti.csi_rs.push_back(csi_rs);
  expect_invalid(MessageId::DlTti, PduType::CsiRs, 0, 0);

  bench.run_until(kSlotOne + 1);
  expect_sent(bench, kSlotOne, expected);
}

// --- Malformed messages, docs/phy.md 6.4
// ----------------------------------------------------------

// Makes the list claim to have n elements, more than there is room for.
template <class T, size_t N>
void claim_size(StaticVector<T, N>& list, uint32_t n) {
  constexpr size_t kSizeAt = (N * sizeof(T) + 3) / 4 * 4;  // behind the storage
  std::memcpy(reinterpret_cast<std::byte*>(&list) + kSizeAt, &n, sizeof n);
  ASSERT_EQ(list.size(), n);
}

CsiRsPdu one_port_csi_rs() {
  return {.start_crb = 0,
          .n_rb = 48,
          .type = kCsiRsNonZeroPower,
          .row = 2,
          .freq_bitmap = 1,
          .l0 = 0,
          .l1 = 0,
          .cdm_type = kCdmNone,
          .density = kDensityOne,
          .scrambling_id = 0,
          .power_offset_db = 0};
}

// One error for the message, and the slot is L1's; the UL grants are lost with the rest.
void malformed_messages(const L1Factory& factory) {
  struct Malformed {
    const char* what;
    int64_t slot;  // of the frame; slot 7 has 6 DL symbols
    void (*make)(DlSlotRequest&);
  };
  constexpr auto kMalformed = std::to_array<Malformed>({
      {"2 SsbPdus", 0, [](DlSlotRequest& m) { claim_size(m.dl_tti.ssb, 2); }},
      {"4 CORESETs", 1, [](DlSlotRequest& m) { claim_size(m.dl_tti.pdcch, 4); }},
      {"17 DCIs", 1, [](DlSlotRequest& m) { claim_size(m.dl_tti.pdcch[0].dci, 17); }},
      {"9 PDSCHs", 1, [](DlSlotRequest& m) { claim_size(m.dl_tti.pdsch, 9); }},
      {"9 ReservedRes", 11, [](DlSlotRequest& m) { claim_size(m.dl_tti.pdsch[0].reserved, 9); }},
      {"5 CSI-RS", 12, [](DlSlotRequest& m) { claim_size(m.dl_tti.csi_rs, 5); }},
      {"a PDSCH in the gap", 7, [](DlSlotRequest& m) { m.dl_tti.pdsch[0].n_symbols = 5; }},
      {"a CORESET in the gap", 7, [](DlSlotRequest& m) { m.dl_tti.pdcch[0].start_symbol = 5; }},
      {"a CSI-RS in the gap", 7,
       [](DlSlotRequest& m) {
         CsiRsPdu csi_rs = one_port_csi_rs();
         csi_rs.l0 = 6;
         m.dl_tti.csi_rs.push_back(csi_rs);
       }},
  });
  const DownlinkCell cell("20mhz");
  constexpr int64_t kFrame = 1022 * kSlotsPerFrame;
  for (const Malformed& malformed : kMalformed) {
    SCOPED_TRACE(malformed.what);
    const int64_t slot = kFrame + malformed.slot;
    Bench bench(factory, cell.config(), kDownlinkOnly);
    bench.start(kFrame - kLead);
    cell.fill(bench, slot);
    malformed.make(bench.dl(slot));
    bench.expect({.slot = slot, .message = MessageId::DlTti, .code = ErrorCode::MsgSlotErr});
    bench.run_until(slot);
    expect_sent(bench, slot, cell.state(slot));
  }
  // Nothing is sent for a CSI-RS without power, so it may lie anywhere.
  Bench bench(factory, cell.config(), kDownlinkOnly);
  bench.start(kFrame - kLead);
  cell.fill(bench, kFrame + 7);
  CsiRsPdu gap = one_port_csi_rs();
  gap.type = kCsiRsZeroPower;
  gap.l0 = 6;
  bench.dl(kFrame + 7).dl_tti.csi_rs.push_back(gap);
  bench.run_until(kFrame + 7);
  expect_sent(bench, kFrame + 7, cell.grid(7));
}

// In slot 1, the UL grants have CCE 10 and CCEs 12 to 15.
void clear_ul_grants(Grid& grid) {
  clear_cces(grid, 10, 1);
  clear_cces(grid, 12, 4);
}

// The rest of the message is sent.
void malformed_ul_grants(const L1Factory& factory) {
  const DownlinkCell cell("20mhz");
  constexpr int64_t kFrame = 1022 * kSlotsPerFrame;
  const auto check = [&](const char* what, int64_t slot, const Grid& expected, const auto& make) {
    SCOPED_TRACE(what);
    Bench bench(factory, cell.config(), kDownlinkOnly);
    bench.start(kFrame - kLead);
    cell.fill(bench, kFrame + slot);
    make(bench.dl(kFrame + slot));
    bench.expect({.slot = kFrame + slot, .message = MessageId::UlDci, .code = ErrorCode::UlDciErr});
    bench.run_until(kFrame + slot);
    expect_sent(bench, kFrame + slot, expected);
  };
  Grid without_grants = cell.grid(1);
  clear_ul_grants(without_grants);
  check("4 CORESETs", 1, without_grants, [](DlSlotRequest& m) { claim_size(m.ul_dci.pdcch, 4); });
  check("17 DCIs", 1, without_grants,
        [](DlSlotRequest& m) { claim_size(m.ul_dci.pdcch[0].dci, 17); });
  check("a CORESET in the gap", 7, cell.grid(7), [](DlSlotRequest& m) {
    m.ul_dci.pdcch.push_back(m.dl_tti.pdcch[0]);
    m.ul_dci.pdcch[0].start_symbol = 5;
  });
}

// The parts of a DlSlotRequest that belong to another slot.
void parts_of_another_slot(const L1Factory& factory) {
  const DownlinkCell cell("20mhz");
  Bench bench(factory, cell.config(), kDownlinkOnly);
  bench.start(kSlotOne - 1 - kLead);
  cell.fill(bench, kSlotOne);
  DlSlotRequest& message = bench.dl(kSlotOne);
  message.tx_data.slot = message.ul_dci.slot = slot_point(kSlotOne + 1);
  // One error for each of them: that the PDSCHs now lack their data goes without saying.
  bench.expect({.slot = kSlotOne, .message = MessageId::TxData, .code = ErrorCode::InvalidSfn});
  bench.expect({.slot = kSlotOne, .message = MessageId::UlDci, .code = ErrorCode::InvalidSfn});
  // L2 does not fill in the parts that it does not need (docs/phy.md 6.2).
  DlSlotRequest& next = bench.dl(kSlotOne + 1);
  next.tx_data.slot = next.ul_dci.slot = {};
  bench.run_until(kSlotOne + 1);
  Grid expected = cell.grid(1);
  clear(expected, 2, 14, 0, 51);
  clear_ul_grants(expected);
  expect_sent(bench, kSlotOne, expected);
}

// PDSCH i of slot 1 has resource blocks 6i to 6i + 5. Those whose data are there are sent.
void tbs_and_pdschs_apart(const L1Factory& factory) {
  struct Change {
    const char* what;
    std::vector<size_t> lost;  // PDSCHs
    void (*make)(DlSlotRequest&);
  };
  const std::vector<Change> changes = {
      {"a TB for no PDSCH", {5}, [](DlSlotRequest& m) { m.tx_data.tbs[5].pdu_index = 77; }},
      {"two TBs for one PDSCH", {5}, [](DlSlotRequest& m) { m.tx_data.tbs[5].pdu_index = 4; }},
      {"TBs of another size",
       {2, 7},
       [](DlSlotRequest& m) {
         ++m.dl_tti.pdsch[2].tb_size_bytes;
         m.dl_tti.pdsch[7].tb_size_bytes -= 8;
       }},
      {"9 TBs", {0, 1, 2, 3, 4, 5, 6, 7}, [](DlSlotRequest& m) { claim_size(m.tx_data.tbs, 9); }},
  };
  const DownlinkCell cell("20mhz");
  for (const Change& change : changes) {
    SCOPED_TRACE(change.what);
    Bench bench(factory, cell.config(), kDownlinkOnly);
    bench.start(kSlotOne - 1 - kLead);
    cell.fill(bench, kSlotOne);
    change.make(bench.dl(kSlotOne));
    bench.expect({.slot = kSlotOne, .message = MessageId::TxData, .code = ErrorCode::TxErr});
    bench.run_until(kSlotOne + 1);
    Grid expected = cell.grid(1);
    for (const size_t i : change.lost) {
      clear(expected, 2, 14, 6 * i, 6 * i + 6);
    }
    expect_sent(bench, kSlotOne, expected);
  }
}

// One message with more invalid DCIs than ind_dl has places, and Stop behind it: the errors give
// way to the answer (docs/phy.md 6.1).
void more_errors_than_the_ring_holds(const L1Factory& factory) {
  const DownlinkCell cell("20mhz");
  Bench bench(factory, cell.config(), kDownlinkOnly);
  bench.start(kSlotOne - 1 - kLead);
  cell.fill(bench, kSlotOne);
  DlSlotRequest& message = bench.dl(kSlotOne);
  PdcchPdu invalid = message.dl_tti.pdcch[0];
  invalid.n_symbols = 4;
  invalid.dci.resize(1);
  while (!invalid.dci.full()) {
    invalid.dci.push_back(invalid.dci[0]);
  }
  message.dl_tti.pdcch.clear();
  message.ul_dci.pdcch.clear();
  for (uint32_t i = 0; i < kMaxPdcch; ++i) {
    message.dl_tti.pdcch.push_back(invalid);
    message.ul_dci.pdcch.push_back(invalid);
    for (uint32_t j = 0; j < kMaxDci; ++j) {
      for (const MessageId id : {MessageId::DlTti, MessageId::UlDci}) {
        bench.tolerate({.slot = kSlotOne,
                        .message = id,
                        .code = ErrorCode::InvalidPdu,
                        .pdu_type = PduType::Pdcch,
                        .rnti = kFirstRnti,
                        .pdu = 256 * i + j});
      }
    }
  }
  bench.run_until(kSlotOne - 4);
  bench.stop();  // in the tick that writes the message
  Grid expected = cell.grid(1);
  clear(expected, 0, 2, 0, 51);
  expect_sent(bench, kSlotOne, expected);
}

// --- Control, docs/phy.md 6.2, 6.4 ---------------------------------------------------------------

void control_states(const L1Factory& factory) {
  const DownlinkCell cell("20mhz");
  const DownlinkCell other("20mhz_ssb1");
  constexpr int64_t kFrame = 1022 * kSlotsPerFrame;
  Bench bench(factory, cell.config(), kDownlinkOnly);
  // A back end that starts here has no cell to go on with.
  ASSERT_EQ(bench.control(Control::Start), ErrorCode::InvalidState) << "before Config";
  ASSERT_EQ(bench.control(Control::Stop), ErrorCode::InvalidState) << "before Config";
  EXPECT_EQ(bench.control(Control::Config, other.config()), ErrorCode::Ok);
  EXPECT_EQ(bench.control(Control::Stop), ErrorCode::InvalidState) << "before Start";
  bench.start(kFrame - kLead);  // with a Config of its own: the second one counts
  EXPECT_GT(bench.l1().dl_budget_us(), 0U);
  EXPECT_LE(bench.l1().dl_budget_us(), factory.max_dl_budget_us);
  EXPECT_EQ(bench.control(Control::Config, other.config()), ErrorCode::InvalidState);
  EXPECT_EQ(bench.control(Control::Start), ErrorCode::InvalidState);
  bench.run_until(kFrame + 13);
  expect_state(bench, cell, kFrame - kLead, kFrame + 13);
  // Bench finds a slot that is sent behind the answer to Stop.
  bench.stop();
  bench.run_until(kFrame + 20);
  EXPECT_EQ(bench.control(Control::Stop), ErrorCode::InvalidState) << "after Stop";
  bench.start(kFrame + 2 * kSlotsPerFrame - kLead);
  bench.run_until(kFrame + 2 * kSlotsPerFrame + 13);
  expect_state(bench, cell, kFrame + 2 * kSlotsPerFrame - kLead, kFrame + 2 * kSlotsPerFrame + 13);
}

// The Error that explains an InvalidConfig is the element before the answer.
uint32_t refused_field(Bench& bench, const ConfigRequest& cell) {
  const size_t before = bench.events().size();
  EXPECT_EQ(bench.control(Control::Config, cell), ErrorCode::InvalidConfig);
  const std::vector<Event>& events = bench.events();
  std::vector<PhyIndication> found;
  for (size_t i = before; i < events.size(); ++i) {
    if (events[i].ring == Event::Ring::Dl) {
      found.push_back(events[i].indication);
    }
  }
  if (found.size() < 2) {
    ADD_FAILURE() << "InvalidConfig without an Error in front of it";
    return 0;
  }
  const PhyIndication& last = found[found.size() - 2];
  EXPECT_EQ(last.type, PhyIndication::Type::Error);
  EXPECT_EQ(last.error.message, MessageId::Config);
  EXPECT_EQ(last.error.code, ErrorCode::InvalidConfig);
  EXPECT_EQ(last.error.pdu_type, PduType::ConfigField);
  return last.error.pdu;
}

// docs/phy.md 6.5: L1 is opened with one limit below what the cell needs. It refuses the cell and
// keeps the one before.
void config_beyond_the_limits(const L1Factory& factory) {
  struct Limit {
    uint32_t field;  // position in ConfigRequest, from 1
    void (*lower)(L1Options&);
    void (*exceed)(ConfigRequest&);
  };
  constexpr std::array<Limit, 7> kLimits = {{
      {8, [](L1Options& limits) { limits.max_carrier_n_rb = 51; }, [](ConfigRequest&) {}},
      {10, [](L1Options& limits) { limits.max_sample_rate_hz = 23'040'000; },
       [](ConfigRequest&) {}},
      {11, [](L1Options& limits) { limits.max_fft_size = 768; }, [](ConfigRequest&) {}},
      {12, [](L1Options&) {}, [](ConfigRequest& cell) { cell.n_tx = 2; }},
      {13, [](L1Options&) {}, [](ConfigRequest& cell) { cell.n_rx = 2; }},
      {22, [](L1Options&) {}, [](ConfigRequest& cell) { cell.max_ue = 5; }},
      {23, [](L1Options& limits) { limits.max_ul_harq = 8; }, [](ConfigRequest&) {}},
  }};
  const DownlinkCell small("20mhz");
  const DownlinkCell large("40mhz");
  constexpr int64_t kFrame = 1022 * kSlotsPerFrame;
  for (const Limit& limit : kLimits) {
    SCOPED_TRACE(testing::Message() << "field " << limit.field);
    BenchOptions options = kDownlinkOnly;
    options.limits = Bench::limits_of(large.config());
    limit.lower(*options.limits);
    ConfigRequest cell = small.config();
    cell.ul_harq_processes = std::min(cell.ul_harq_processes, options.limits->max_ul_harq);
    ConfigRequest refused = large.config();
    limit.exceed(refused);
    // The memory of the samples is that of the small cell, which is the only one to run.
    Bench bench(factory, cell, options);
    ASSERT_EQ(refused_field(bench, refused), limit.field);
    ASSERT_EQ(bench.control(Control::Start), ErrorCode::InvalidState);
    ASSERT_EQ(bench.control(Control::Config, cell), ErrorCode::Ok);
    ASSERT_EQ(refused_field(bench, refused), limit.field);
    // Start without another Config: the small cell is still there.
    bench.start(kFrame - kLead, false);
    bench.run_until(kFrame + 1);
    expect_state(bench, small, kFrame - kLead, kFrame + 1);
  }
}

// docs/phy.md 1.3: L1 calculates the frequencies of the cell once more. Which of the fields of a
// contradiction it names is up to it.
void contradictory_config(const L1Factory& factory) {
  struct Change {
    const char* what;
    void (*make)(ConfigRequest&);
  };
  constexpr std::array<Change, 8> kChanges = {{
      {"Point A of another carrier",
       [](ConfigRequest& cell) { cell.dl_point_a_arfcn = cell.ul_point_a_arfcn += 24; }},
      {"carrier between the raster points",
       [](ConfigRequest& cell) {
         cell.dl_carrier_center_arfcn = cell.ul_carrier_center_arfcn += 1;
       }},
      {"SSB outside of the carrier", [](ConfigRequest& cell) { cell.ssb_arfcn += 96 * 20; }},
      {"SSB off the sync raster", [](ConfigRequest& cell) { cell.ssb_arfcn += 24; }},
      {"k_SSB of another SSB", [](ConfigRequest& cell) { cell.ssb.k_ssb ^= 2; }},
      {"offsetToPointA of another SSB",
       [](ConfigRequest& cell) { cell.ssb.offset_to_point_a += 2; }},
      {"CORESET 0 outside of the carrier",  // index 10 to 12 instead of 11
       [](ConfigRequest& cell) { cell.ssb.mib = (cell.ssb.mib & ~(0xFU << 7)) | 10U << 7; }},
      {"dmrs-TypeA-Position of another cell",
       [](ConfigRequest& cell) { cell.dmrs_type_a_position = 3; }},
  }};
  const DownlinkCell cell("20mhz");
  Bench bench(factory, cell.config(), kDownlinkOnly);
  EXPECT_EQ(bench.control(Control::Config, cell.config()), ErrorCode::Ok);
  for (const Change& change : kChanges) {
    SCOPED_TRACE(change.what);
    ConfigRequest changed = cell.config();
    change.make(changed);
    const uint32_t field = refused_field(bench, changed);
    EXPECT_TRUE(field >= 1 && field <= 24) << field;
  }
}

constexpr std::array<L1Check, 17> kChecks = {{
    {"LateMessages", Row::DownlinkContract, late_dl_messages},
    {"SeveralSlotsInOneStep", Row::DownlinkContract, several_slots_in_one_step},
    {"MessagesForOtherSlots", Row::DownlinkContract, messages_for_other_slots},
    {"MessagesOutsideRunning", Row::DownlinkContract, messages_outside_running},
    {"NothingBeforeStep", Row::DownlinkContract, nothing_before_step},
    {"LastHyperframe", Row::DownlinkContract, time_goes_on_behind_the_last_hyperframe},
    {"MibOfL2", Row::DownlinkContract, mib_of_l2},
    {"MibWithoutMessages", Row::DownlinkContract, mib_without_messages},
    {"InvalidPdus", Row::DownlinkContract, invalid_dl_pdus},
    {"MalformedMessages", Row::DownlinkContract, malformed_messages},
    {"MalformedUlGrants", Row::DownlinkContract, malformed_ul_grants},
    {"PartsOfAnotherSlot", Row::DownlinkContract, parts_of_another_slot},
    {"TbsAndPdschsApart", Row::DownlinkContract, tbs_and_pdschs_apart},
    {"MoreErrorsThanPlaces", Row::DownlinkContract, more_errors_than_the_ring_holds},
    {"ControlStates", Row::DownlinkContract, control_states},
    {"ConfigBeyondLimits", Row::DownlinkContract, config_beyond_the_limits},
    {"ContradictoryConfig", Row::DownlinkContract, contradictory_config},
}};

}  // namespace

std::span<const L1Check> downlink_contract_checks() noexcept { return kChecks; }

}  // namespace gstack::phy::backend
