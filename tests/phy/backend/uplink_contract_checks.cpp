// The contract row of docs/phy.md 8.2 for the UL: HARQ records, late, malformed and invalid
// requests, the deadline, an empty tb_ul, Stop (docs/phy.md 6.1, 6.4, 6.5).

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "tests/phy/backend/air.h"
#include "tests/phy/backend/checks.h"
#include "tests/phy/backend/downlink_cell.h"
#include "tests/phy/backend/messages_from_vectors.h"
#include "tests/phy/backend/uplink_signals.h"
#include "tests/vectors/io/vector_file.h"

namespace gstack::phy::backend {
namespace {

using vectors::Case;
using vectors::VectorFile;

constexpr int64_t kFirstSlot = 4;

using Bits = std::vector<uint8_t>;

void put_on_air(Bench& bench, int64_t slot, const Grid& grid, double snr_db) {
  Air air(bench.carrier(), 1, {.snr_db = snr_db}, static_cast<uint64_t>(slot));
  bench.receive(
      slot, air.pass(slot_start_sample(slot, static_cast<uint32_t>(bench.carrier().slot_samples())),
                     modulate(bench.carrier(), slot_point(slot).slot, grid)));
}

void expect_invalid_pusch(Bench& bench, int64_t slot, uint16_t rnti, uint32_t handle) {
  bench.expect({.slot = slot,
                .message = MessageId::UlTti,
                .code = ErrorCode::InvalidPdu,
                .pdu_type = PduType::Pusch,
                .rnti = rnti,
                .pdu = handle});
}

// A cell in which one UE after the other gets the whole band of an UL slot.
//
// A HARQ record cannot be seen from outside. What shows it is a probe: a retransmission of which
// only the DM-RS arrive. It adds nothing to the soft bits, so it is decoded if and only if L1 still
// has those of the transmission before.
class HarqCell {
 public:
  // first_slot: number 4 of a frame.
  explicit HarqCell(const L1Factory& factory, const char* channel = "A3-12",
                    const BenchOptions& options = {}, int64_t first_slot = kFirstSlot)
      : channel_(channel),
        bench_(factory, channel_.cell(), options),
        slot_(first_slot - kFirstSlot - 1) {
    bench_.start(first_slot);
  }

  Bench& bench() { return bench_; }
  const ReferenceChannel& channel() const { return channel_; }

  // The next UL slot whose request can still be written in time.
  int64_t next_slot() {
    do {
      slot_ += slot_ % 10 == 8 ? 1 : 9;
    } while (slot_ - bench_.cell().dl_lead_slots - 1 < bench_.next_tick());
    return slot_;
  }
  PuschPdu pdu(uint8_t process, bool new_data, uint8_t rv = 0) const {
    PuschPdu pdu = channel_.pdu(rv, new_data);
    pdu.harq_id = process;
    return pdu;
  }

  void put_data_on_air(int64_t slot, double snr_db = 30) {
    put_on_air(bench_, slot, channel_.grid(slot, channel_.bits(0)), snr_db);
  }
  // The opposite of every bit: added to the soft bits of the TB, it would leave nothing of them.
  Grid grid_of_opposite(int64_t slot) const {
    Bits bits = channel_.bits(0);
    for (uint8_t& bit : bits) {
      bit ^= 1;
    }
    return channel_.grid(slot, bits);
  }

  // Each of these takes the next slot and waits for its results.
  const CrcEntry& send(const PuschPdu& pdu) {
    const int64_t slot = next_slot();
    put_data_on_air(slot);
    return finish(slot, pdu);
  }
  const CrcEntry& send_nothing(const PuschPdu& pdu) { return finish(next_slot(), pdu); }
  bool probe(uint8_t process, bool new_data = false, uint8_t rv = 0) {
    const int64_t slot = next_slot();
    // At 0 dB the empty elements give small LLRs.
    put_on_air(bench_, slot, channel_.grid(slot, {}), 0);
    const CrcEntry& crc = finish(slot, pdu(process, new_data, rv));
    EXPECT_EQ(crc.pusch.state, DetState::Present) << "the DM-RS are there";
    if (crc.tb_ok) {
      EXPECT_EQ(bench_.tb(crc.handle), channel_.tb());
    }
    return crc.tb_ok;
  }
  // Soft bits without a decoded TB: the clock has passed the deadline when the samples come.
  void fill_soft_buffer(uint8_t process, double snr_db = 30) {
    const int64_t slot = next_slot();
    put_data_on_air(slot, snr_db);
    fill_soft_buffers(slot, {bench_.add(slot, pdu(process, true))});
  }
  // The same for all of these PUSCHs of a slot.
  void fill_soft_buffers(int64_t slot, const std::vector<uint32_t>& handles) {
    bench_.run_until(slot);
    bench_.run_clock_ahead(6);
    bench_.run_slot(slot);
    bench_.run_clock_ahead(0);
    for (const uint32_t handle : handles) {
      const CrcEntry& crc = bench_.crc(handle);
      EXPECT_EQ(crc.pusch.state, DetState::Present);
      EXPECT_TRUE(crc.deadline_hit);
      EXPECT_FALSE(crc.tb_ok);
    }
    // The clock does not go back, but the samples catch up with it before the next period.
  }
  const CrcEntry& finish(int64_t slot, const PuschPdu& pdu) {
    const uint32_t handle = bench_.add(slot, pdu);
    bench_.run_slot(slot);
    return bench_.crc(handle);
  }

 private:
  ReferenceChannel channel_;
  Bench bench_;
  int64_t slot_;
};

// --- HARQ records, docs/phy.md 6.1 ---------------------------------------------------------------

void harq_records(const L1Factory& factory) {
  HarqCell cell(factory);
  Bench& bench = cell.bench();
  const uint16_t rnti = cell.pdu(0, true).rnti;

  {
    SCOPED_TRACE("a new TB, and a retransmission of which L1 has seen nothing before");
    EXPECT_TRUE(cell.send(cell.pdu(0, true)).tb_ok);
    EXPECT_TRUE(cell.send(cell.pdu(1, false)).tb_ok);
  }
  {
    SCOPED_TRACE("soft bits are kept until the TB is right");
    cell.fill_soft_buffer(0);
    EXPECT_TRUE(cell.probe(0));
    EXPECT_FALSE(cell.probe(2)) << "of another process";
  }
  {
    SCOPED_TRACE("new data begin with an empty buffer");
    cell.fill_soft_buffer(3);
    EXPECT_FALSE(cell.probe(3, true));
  }
  {
    SCOPED_TRACE("HarqRelease comes before the PDUs and names single processes");
    cell.fill_soft_buffer(4);
    cell.fill_soft_buffer(5);
    const size_t held = bench.tb_ul_held();
    const int64_t slot = cell.next_slot();
    bench.ul(slot).harq_release.push_back({.rnti = rnti, .harq_mask = 1U << 4});
    bench.run_slot(slot);
    EXPECT_EQ(bench.tb_ul_held(), held - 1);
    EXPECT_FALSE(cell.probe(4));
    EXPECT_TRUE(cell.probe(5));
  }
  {
    SCOPED_TRACE("released and begun again in one request");
    cell.fill_soft_buffer(8);
    int64_t slot = cell.next_slot();
    bench.ul(slot).harq_release.push_back({.rnti = rnti, .harq_mask = 1U << 8});
    cell.put_data_on_air(slot);
    cell.fill_soft_buffers(slot, {bench.add(slot, cell.pdu(8, true))});
    EXPECT_TRUE(cell.probe(8)) << "the new TB is gone";
    cell.fill_soft_buffer(9);
    slot = cell.next_slot();
    bench.ul(slot).harq_release.push_back({.rnti = rnti, .harq_mask = 1U << 9});
    put_on_air(bench, slot, cell.channel().grid(slot, {}), 0);
    EXPECT_FALSE(cell.finish(slot, cell.pdu(9, false)).tb_ok) << "the old TB is still there";
  }
  {
    SCOPED_TRACE("DTX of a retransmission changes nothing");
    cell.fill_soft_buffer(6);
    const CrcEntry& crc = cell.send_nothing(cell.pdu(6, false));
    EXPECT_EQ(crc.pusch.state, DetState::Dtx);
    EXPECT_TRUE(cell.probe(6));
  }
  {
    SCOPED_TRACE("DTX of new data drops the old TB");
    cell.fill_soft_buffer(7);
    EXPECT_EQ(cell.send_nothing(cell.pdu(7, true)).pusch.state, DetState::Dtx);
    EXPECT_FALSE(cell.probe(7));
  }
  bench.stop();
  EXPECT_EQ(bench.tb_ul_held(), 0U);
}

// What L1 must not add to the soft bits of a TB: signals that would destroy them.
void soft_bits_are_protected(const L1Factory& factory) {
  HarqCell cell(factory, "A4-12");
  Bench& bench = cell.bench();
  {
    SCOPED_TRACE("a slot with lost samples");
    cell.fill_soft_buffer(0);
    const int64_t slot = cell.next_slot();
    put_on_air(bench, slot, cell.grid_of_opposite(slot), 30);
    bench.lose(slot, 700);  // of the last symbol
    EXPECT_EQ(cell.finish(slot, cell.pdu(0, false)).pusch.state, DetState::NotProcessed);
    EXPECT_TRUE(cell.probe(0));
  }
  {
    SCOPED_TRACE("DTX, though the band is full of another signal");
    // Noise alone passes for a PUSCH once in 100 times.
    bool was_dtx = false;
    for (uint8_t process = 1; process < 5 && !was_dtx; ++process) {
      cell.fill_soft_buffer(process, 11.5);
      const int64_t slot = cell.next_slot();
      Grid grid = cell.grid_of_opposite(slot);
      const PuschPdu pdu = cell.pdu(process, false);
      for (size_t l = 0; l < kSymbols; ++l) {
        if ((pdu.dmrs_symbol_mask >> l & 1) != 0) {
          clear(grid, l, l + 1, 0, bench.cell().carrier_n_rb);
        }
      }
      put_on_air(bench, slot, grid, 50);
      was_dtx = cell.finish(slot, pdu).pusch.state == DetState::Dtx;
      EXPECT_TRUE(!was_dtx || cell.probe(process));
    }
    EXPECT_TRUE(was_dtx);
  }
}

// The rows of the base graph that take part are those of all transmissions together (docs/phy.md
// 6.1). The first one alone can be decoded, but not without its parity bits; then comes a version
// that has none of them, and says nothing of its own.
void rows_of_all_transmissions(const L1Factory& factory) {
  constexpr double kSnrDb = 11.5;
  HarqCell cell(factory, "A4-12");
  const int64_t slot = cell.next_slot();
  cell.put_data_on_air(slot, kSnrDb);
  EXPECT_TRUE(cell.finish(slot, cell.pdu(0, true)).tb_ok);
  cell.fill_soft_buffer(1, kSnrDb);
  EXPECT_TRUE(cell.probe(1, false, 2));
}

// The CRC of a TB with several code blocks is not the CRC of any of them.
void wrong_crc_of_the_tb(const L1Factory& factory) {
  HarqCell cell(factory, "A4-12");
  const int64_t slot = cell.next_slot();
  put_on_air(cell.bench(), slot, cell.channel().grid(slot, cell.channel().bits_with_wrong_crc()),
             30);
  const CrcEntry& crc = cell.finish(slot, cell.pdu(0, true));
  EXPECT_EQ(crc.pusch.state, DetState::Present);
  EXPECT_FALSE(crc.tb_ok);
  EXPECT_FALSE(crc.deadline_hit);
  EXPECT_TRUE(cell.send(cell.pdu(0, true)).tb_ok);
}

// SFN and hyperframe number begin again at 0: neither the requests nor the records notice it.
void uplink_goes_on_behind_the_last_hyperframe(const L1Factory& factory) {
  HarqCell cell(factory, "A3-12", {}, kSlotPointPeriod - 16);
  Bench& bench = cell.bench();
  // The request for the last slot comes two ticks late, and those are in the next hyperframe.
  constexpr int64_t kLast = kSlotPointPeriod - 1;
  cell.put_data_on_air(kLast);
  const uint32_t late = bench.add(kLast, cell.pdu(2, true));
  bench.send_ul_in(kLast, kLast + 3);
  EXPECT_TRUE(cell.send(cell.pdu(0, true)).tb_ok);
  cell.fill_soft_buffer(1);
  const int64_t slot = cell.next_slot();
  EXPECT_EQ(slot, kSlotPointPeriod + 8);
  put_on_air(bench, slot, cell.channel().grid(slot, {}), 0);
  EXPECT_TRUE(cell.finish(slot, cell.pdu(1, false)).tb_ok) << "soft bits of the last hyperframe";
  EXPECT_EQ(bench.crc(late).pusch.state, DetState::NotProcessed);
  EXPECT_TRUE(cell.send(cell.pdu(0, true)).tb_ok);
}

// Two UEs side by side, both with HARQ process 3.
void two_ues_with_one_process_number(const L1Factory& factory) {
  constexpr uint8_t kProcess = 3;
  HarqCell cell(factory, "A4-32");
  Bench& bench = cell.bench();
  const ReferenceChannel& one = cell.channel();
  const ReferenceChannel other("A4-32/stationary");
  const auto add = [&](int64_t slot, const ReferenceChannel& ue, bool new_data) {
    PuschPdu pdu = ue.pdu(0, new_data);
    pdu.harq_id = kProcess;
    return bench.add(slot, pdu);
  };
  const auto grid_of_both = [&](int64_t slot, bool with_data) {
    Grid grid = one.grid(slot, with_data ? one.bits(0) : Bits{});
    grid += other.grid(slot, with_data ? other.bits(0) : Bits{});
    return grid;
  };
  const auto expect_both = [&](int64_t slot, uint32_t handle, uint32_t other_handle) {
    bench.run_slot(slot);
    EXPECT_TRUE(bench.crc(handle).tb_ok);
    EXPECT_TRUE(bench.crc(other_handle).tb_ok);
    EXPECT_TRUE(bench.tb(handle) == one.tb());
    EXPECT_TRUE(bench.tb(other_handle) == other.tb());
  };
  const auto fill = [&] {
    const int64_t slot = cell.next_slot();
    put_on_air(bench, slot, grid_of_both(slot, true), 30);
    cell.fill_soft_buffers(slot, {add(slot, one, true), add(slot, other, true)});
  };
  // As HarqCell::probe(), for either UE.
  const auto probe = [&](const ReferenceChannel& ue) {
    const int64_t slot = cell.next_slot();
    put_on_air(bench, slot, ue.grid(slot, {}), 0);
    const uint32_t handle = add(slot, ue, false);
    bench.run_slot(slot);
    const bool tb_ok = bench.crc(handle).tb_ok;
    EXPECT_TRUE(!tb_ok || bench.tb(handle) == ue.tb());
    return tb_ok;
  };
  {
    SCOPED_TRACE("decoded in the same slot");
    const int64_t slot = cell.next_slot();
    put_on_air(bench, slot, grid_of_both(slot, true), 30);
    const uint32_t handle = add(slot, one, true);
    expect_both(slot, handle, add(slot, other, true));
  }
  {
    SCOPED_TRACE("sent again in the same slot");
    fill();
    const int64_t slot = cell.next_slot();
    put_on_air(bench, slot, grid_of_both(slot, false), 0);
    const uint32_t handle = add(slot, one, false);
    expect_both(slot, handle, add(slot, other, false));
  }
  {
    SCOPED_TRACE("one of them is released");
    fill();
    const int64_t slot = cell.next_slot();
    bench.ul(slot).harq_release.push_back(
        {.rnti = one.pdu(0, true).rnti, .harq_mask = 1U << kProcess});
    bench.run_slot(slot);
    EXPECT_FALSE(probe(one));
    EXPECT_TRUE(probe(other));
  }
  {
    SCOPED_TRACE("one of them begins a new TB");
    fill();
    PuschPdu pdu = one.pdu(0, true);
    pdu.harq_id = kProcess;
    EXPECT_EQ(cell.send_nothing(pdu).pusch.state, DetState::Dtx);
    EXPECT_FALSE(probe(one));
    EXPECT_TRUE(probe(other));
  }
}

// Only the first PUSCH that names a process of a UE gets it; the next ones are invalid.
void process_twice_in_a_slot(const L1Factory& factory) {
  HarqCell cell(factory, "A4-32");
  Bench& bench = cell.bench();
  const ReferenceChannel& one = cell.channel();
  const ReferenceChannel other("A4-32/stationary");
  uint8_t process = 0;
  for (const bool new_data : {true, false}) {
    SCOPED_TRACE(new_data ? "new data" : "a retransmission");
    const PuschPdu first = cell.pdu(process++, true);
    PuschPdu second = other.pdu(0, new_data);
    second.rnti = first.rnti;
    second.harq_id = first.harq_id;
    const int64_t slot = cell.next_slot();
    Grid grid = one.grid(slot, one.bits(0));
    grid += other.grid(slot, other.bits(0));
    put_on_air(bench, slot, grid, 30);
    const uint32_t first_handle = bench.add(slot, first);
    const uint32_t second_handle = bench.add(slot, second);
    expect_invalid_pusch(bench, slot, second.rnti, second_handle);
    cell.fill_soft_buffers(slot, {first_handle});
    EXPECT_EQ(bench.crc(second_handle).pusch.state, DetState::NotProcessed);
    EXPECT_TRUE(cell.probe(first.harq_id)) << "the record of the first one has changed";
  }
}

void retransmission_of_another_tb(const L1Factory& factory) {
  HarqCell cell(factory);
  Bench& bench = cell.bench();
  const auto expect_invalid = [&](void (*change)(PuschPdu&)) {
    PuschPdu pdu = cell.pdu(0, false);
    change(pdu);
    const int64_t slot = cell.next_slot();
    cell.put_data_on_air(slot);
    const uint32_t handle = bench.add(slot, pdu);
    expect_invalid_pusch(bench, slot, pdu.rnti, handle);
    bench.run_slot(slot);
    EXPECT_EQ(bench.crc(handle).pusch.state, DetState::NotProcessed);
  };
  cell.fill_soft_buffer(0);
  expect_invalid([](PuschPdu& pdu) { pdu.tb_size_bytes -= 8; });
  expect_invalid([](PuschPdu& pdu) { pdu.ldpc_base_graph = 1; });
  expect_invalid([](PuschPdu& pdu) { pdu.tbs_lbrm_bytes = 50'000; });
  EXPECT_TRUE(cell.probe(0)) << "the record has changed";
}

// A code block that is right stays in the block of tb_ul and is not decoded again.
void decoded_code_blocks_stay(const L1Factory& factory) {
  HarqCell cell(factory, "A4-12");
  const ReferenceChannel& channel = cell.channel();
  ASSERT_EQ(channel.n_code_blocks(), 3U);
  const std::vector<uint8_t> sent = channel.bits(0);
  const ReferenceChannel::Range middle = channel.code_block(1);
  // Every eighth bit of code block 1 is wrong: a channel with these errors carries 0.46 bits per
  // bit, less than the code rate of 0.64.
  std::vector<uint8_t> first = sent;
  for (size_t i = middle.begin; i < middle.end; i += 8) {
    first[i + i / 8 % 8] ^= 1;
  }
  // Then the opposite of everything but this code block. Added to the soft bits of the others it
  // would leave nothing of them.
  std::vector<uint8_t> second(sent.size());
  for (size_t i = 0; i < sent.size(); ++i) {
    second[i] = sent[i] ^ (i >= middle.begin && i < middle.end ? 0 : 1);
  }
  const int64_t slot = cell.next_slot();
  put_on_air(cell.bench(), slot, channel.grid(slot, first), 30);
  const CrcEntry partly = cell.finish(slot, cell.pdu(0, true));
  EXPECT_FALSE(partly.tb_ok);
  EXPECT_EQ(partly.cb_ok_mask, 0b101);
  EXPECT_FALSE(partly.deadline_hit);
  const int64_t next = cell.next_slot();
  put_on_air(cell.bench(), next, channel.grid(next, second), 30);
  const CrcEntry& all = cell.finish(next, cell.pdu(0, false));
  EXPECT_TRUE(all.tb_ok);
  EXPECT_EQ(cell.bench().tb(all.handle), channel.tb());
}

// --- Deadline ------------------------------------------------------------------------------------

void decoding_deadline(const L1Factory& factory) {
  HarqCell cell(factory, "A3-13");
  Bench& bench = cell.bench();
  {
    SCOPED_TRACE("the earliest tick that L2 may ask for");
    const int64_t slot = cell.next_slot();
    bench.ul(slot).pusch_due = slot_point(slot + 2);
    cell.put_data_on_air(slot);
    const CrcEntry& crc = cell.finish(slot, cell.pdu(0, true));
    EXPECT_TRUE(crc.tb_ok);
    EXPECT_FALSE(crc.deadline_hit);
  }
  cell.fill_soft_buffer(1);
  EXPECT_TRUE(cell.probe(1));
}

// --- Requests that are late, malformed or invalid, docs/phy.md 6.4 -------------------------------

void expect_not_processed(Bench& bench, uint32_t pusch, uint32_t pucch) {
  EXPECT_EQ(bench.crc(pusch).pusch.state, DetState::NotProcessed);
  for (const uint32_t handle : {pusch, pucch}) {
    const UciEntry& uci = *bench.uci(handle);
    for (const UciPart* const part : {&uci.harq, &uci.sr, &uci.csi1, &uci.csi2}) {
      if (part->n_bits != 0) {
        EXPECT_EQ(part->detection.state, DetState::NotProcessed);
      }
    }
  }
}

// A PUSCH with UCI and a PUCCH, both of which arrive well.
struct PairOfPdus {
  explicit PairOfPdus(Bench& bench, int64_t slot) {
    const VectorFile pusch = VectorFile::open("uplink/pusch_uci.vec");
    const VectorFile pucch = VectorFile::open("uplink/pucch.vec");
    const Case& data = pusch["qm4/ack2_csi2_csi4"];
    const Case& ack = pucch["f0/harq_11_sr1"];
    PuschPdu pusch_pdu = pusch_of(data);
    pusch_pdu.new_data = true;
    const PucchPdu pucch_pdu = pucch_of(ack, bench.cell(), 20, 30);
    pusch_handle = bench.add(slot, pusch_pdu);
    pucch_handle = bench.add(slot, pucch_pdu);
    Grid grid = pusch_grid(data);
    grid += pucch_grid(ack, bench.cell(), pucch_pdu);
    Air air(bench.carrier(), 1, {.snr_db = 30}, 1);
    bench.receive(slot, air.pass(slot_start_sample(
                                     slot, static_cast<uint32_t>(bench.carrier().slot_samples())),
                                 modulate(bench.carrier(), slot_point(slot).slot, grid)));
  }
  uint32_t pusch_handle = 0, pucch_handle = 0;
};

// The UCI does not wait for the TB (docs/phy.md 5.4), nor does it share its fate.
void uci_behind_the_deadline(const L1Factory& factory) {
  Bench bench(factory, make_cell({}));
  bench.start(kFirstSlot);
  const PairOfPdus pdus(bench, 8);
  bench.run_until(8);
  bench.run_clock_ahead(6);
  bench.run_slot(8);
  EXPECT_TRUE(bench.crc(pdus.pusch_handle).deadline_hit);
  const VectorFile pusch = VectorFile::open("uplink/pusch_uci.vec");
  const Case& sent = pusch["qm4/ack2_csi2_csi4"];
  const UciEntry& uci = *bench.uci(pdus.pusch_handle);
  EXPECT_EQ(uci.csi2.detection.state, DetState::Present);
  EXPECT_EQ(Bench::bits(uci, uci.csi2), sent["csi2"].unpack_bits());
  const UciEntry& of_pucch = *bench.uci(pdus.pucch_handle);
  EXPECT_EQ(of_pucch.harq.detection.state, DetState::Present);
  EXPECT_EQ(Bench::bits(of_pucch, of_pucch.harq), (Bits{1, 1}));
}

// Bench knows when L1 looks for the request of a slot, and wants one LateRequest then if it is not
// there.
void late_ul_requests(const L1Factory& factory) {
  Bench bench(factory, make_cell({}));
  bench.start(kFirstSlot);
  const PairOfPdus first(bench, 8);
  bench.send_ul_in(8, 8 + 2);
  bench.send_ul_in(9, Bench::kNever);
  // Two late ones before one in time.
  const PairOfPdus second(bench, 28);
  bench.send_ul_in(28, 34);
  bench.send_ul_in(29, 34);
  // One in time before one that never comes.
  const PairOfPdus third(bench, 48);
  bench.send_ul_in(49, Bench::kNever);
  bench.run_slot(49);
  expect_not_processed(bench, first.pusch_handle, first.pucch_handle);
  expect_not_processed(bench, second.pusch_handle, second.pucch_handle);
  EXPECT_TRUE(bench.crc(third.pusch_handle).tb_ok);
}

void late_requests_and_records(const L1Factory& factory) {
  HarqCell cell(factory);
  Bench& bench = cell.bench();
  const uint16_t rnti = cell.pdu(0, true).rnti;
  // The request for a slot whose samples have been taken two ticks before.
  const auto send_late = [&](const PuschPdu* pdu, uint16_t released) {
    const int64_t slot = cell.next_slot();
    if (released != 0) {
      bench.ul(slot).harq_release.push_back({.rnti = rnti, .harq_mask = released});
    }
    if (pdu != nullptr) {
      static_cast<void>(bench.add(slot, *pdu));
    }
    bench.send_ul_in(slot, slot + 3);
    bench.run_until(slot + 3);
  };
  const PuschPdu again = cell.pdu(0, false);
  const PuschPdu other = cell.pdu(1, true);
  cell.fill_soft_buffer(0);
  send_late(&again, 0);
  EXPECT_TRUE(cell.probe(0)) << "a late retransmission changes nothing";
  cell.fill_soft_buffer(1);
  send_late(&other, 0);
  EXPECT_FALSE(cell.probe(1)) << "late new data drop the old TB";
  cell.fill_soft_buffer(2);
  send_late(nullptr, 1U << 2);
  EXPECT_FALSE(cell.probe(2)) << "a late HarqRelease counts";
}

void request_with_an_early_due(const L1Factory& factory) {
  Bench bench(factory, make_cell({}));
  bench.start(kFirstSlot);
  const PairOfPdus pdus(bench, 8);
  bench.ul(8).pusch_due = slot_point(9);
  bench.expect({.slot = 8, .message = MessageId::UlTti, .code = ErrorCode::MsgSlotErr});
  bench.run_slot(8);
  expect_not_processed(bench, pdus.pusch_handle, pdus.pucch_handle);
}

void invalid_ul_pdus(const L1Factory& factory) {
  ConfigRequest cell = make_cell({});
  cell.prach.freq_start_crb = 30;
  Bench bench(factory, cell);
  bench.start(kFirstSlot);
  constexpr int64_t kSlot = 19;
  const VectorFile pusch = VectorFile::open("uplink/pusch.vec");
  const VectorFile with_uci = VectorFile::open("uplink/pusch_uci.vec");
  const VectorFile pucch = VectorFile::open("uplink/pucch.vec");
  const auto expect_invalid = [&](PduType type, uint16_t rnti, uint32_t pdu) {
    bench.expect({.slot = kSlot,
                  .message = MessageId::UlTti,
                  .code = ErrorCode::InvalidPdu,
                  .pdu_type = type,
                  .rnti = rnti,
                  .pdu = pdu});
  };
  // Good ones between the others.
  const Case& data = pusch["port0"];
  PuschPdu good = pusch_of(data);
  good.new_data = true;
  PuschPdu wrong_size = good;
  wrong_size.harq_id = 1;
  wrong_size.freq.start_vrb = 20;
  wrong_size.code_rate_x10240 = 6'160;  // the TB size belongs to 4900
  PuschPdu outside = pusch_of(with_uci["qm4/ack2_csi2_csi4"]);
  outside.new_data = true;
  outside.harq_id = 2;
  outside.freq.start_vrb = 45;  // 8 RBs
  const uint32_t wrong_size_handle = bench.add(kSlot, wrong_size);
  const uint32_t good_handle = bench.add(kSlot, good);
  const uint32_t outside_handle = bench.add(kSlot, outside);
  expect_invalid(PduType::Pusch, wrong_size.rnti, wrong_size_handle);
  expect_invalid(PduType::Pusch, outside.rnti, outside_handle);
  const Case& ack = pucch["f1/bits_10"];
  const PucchPdu good_pucch = pucch_of(ack, bench.cell(), 0, 50);
  PucchPdu short_pucch = good_pucch;
  short_pucch.start_prb = 1;
  short_pucch.second_hop_prb = 49;
  short_pucch.n_symbols = 3;  // format 1 has 4 to 14
  const uint32_t short_handle = bench.add(kSlot, short_pucch);
  const uint32_t good_pucch_handle = bench.add(kSlot, good_pucch);
  expect_invalid(PduType::Pucch, short_pucch.rnti, short_handle);
  bench.ul(kSlot).prach.push_back(
      {.format = kPrachFormatA2, .start_symbol = 9, .n_occasions_time = 1, .fd_occasion = 0});
  bench.ul(kSlot).prach.push_back(  // the cell has one occasion in frequency
      {.format = kPrachFormatA2, .start_symbol = 9, .n_occasions_time = 1, .fd_occasion = 3});
  expect_invalid(PduType::Prach, 0, 1);

  Grid grid = pusch_grid(data);
  grid += pucch_grid(ack, bench.cell(), good_pucch);
  Air air(bench.carrier(), 1, {.snr_db = 30}, 1);
  bench.receive(kSlot, air.pass(slot_start_sample(
                                    kSlot, static_cast<uint32_t>(bench.carrier().slot_samples())),
                                modulate(bench.carrier(), kSlot, grid)));
  bench.run_slot(kSlot);
  EXPECT_EQ(bench.crc(wrong_size_handle).pusch.state, DetState::NotProcessed);
  expect_not_processed(bench, outside_handle, short_handle);
  EXPECT_TRUE(bench.crc(good_handle).tb_ok);
  const UciEntry& uci = *bench.uci(good_pucch_handle);
  EXPECT_EQ(Bench::bits(uci, uci.harq), ack["bits"].unpack_bits());
}

void lost_samples(const L1Factory& factory) {
  HarqCell cell(factory);
  Bench& bench = cell.bench();
  cell.fill_soft_buffer(0);
  const int64_t slot = cell.next_slot();
  // Complete data, but L1 is told that the last symbol is missing.
  cell.put_data_on_air(slot);
  bench.lose(slot, 700);
  EXPECT_EQ(cell.finish(slot, cell.pdu(0, false)).pusch.state, DetState::NotProcessed);
  EXPECT_TRUE(cell.probe(0)) << "nothing was received, so nothing has changed";
  const PairOfPdus pdus(bench, 98);
  bench.lose(98, 11'520);
  bench.run_slot(98);
  expect_not_processed(bench, pdus.pusch_handle, pdus.pucch_handle);
}

// --- tb_ul without a free block ------------------------------------------------------------------

void empty_pool(const L1Factory& factory) {
  HarqCell cell(factory, "A3-12", {.tb_ul_blocks = 1, .keep_rx_data = true});
  Bench& bench = cell.bench();
  EXPECT_TRUE(cell.send(cell.pdu(0, true)).tb_ok);
  // L2 keeps the only block.
  const int64_t slot = cell.next_slot();
  cell.put_data_on_air(slot);
  const PuschPdu pdu = cell.pdu(1, true);
  const uint32_t handle = bench.add(slot, pdu);
  bench.expect({.slot = slot,
                .message = MessageId::UlTti,
                .code = ErrorCode::PoolExhausted,
                .pdu_type = PduType::Pusch,
                .rnti = pdu.rnti,
                .pdu = handle});
  bench.run_slot(slot);
  const CrcEntry& crc = bench.crc(handle);
  EXPECT_EQ(crc.pusch.state, DetState::Present);
  EXPECT_FALSE(crc.tb_ok);
  EXPECT_FALSE(crc.deadline_hit);
  bench.drop_rx_data();
  EXPECT_TRUE(cell.probe(1)) << "the soft bits are lost";
}

// --- Stop, docs/phy.md 6.4 -----------------------------------------------------------------------

// Bench checks that every PDU has its results and that no block is held when the answer comes.
void stop_with_open_requests(const L1Factory& factory) {
  Bench bench(factory, make_cell({}));
  bench.start(kFirstSlot);
  const PairOfPdus received(bench, 8);
  const PairOfPdus waiting(bench, 9);
  bench.run_until(8);
  // The same step gets the samples of slot 8 and the Stop.
  bench.stop();
  EXPECT_TRUE(bench.crc(received.pusch_handle).tb_ok);
  expect_not_processed(bench, waiting.pusch_handle, waiting.pucch_handle);
}

void records_end_with_the_cell(const L1Factory& factory) {
  HarqCell cell(factory);
  Bench& bench = cell.bench();
  cell.fill_soft_buffer(0);
  EXPECT_EQ(bench.tb_ul_held(), 1U);
  bench.stop();
  // Behind everything HarqCell has done: a period later, without another Config.
  int64_t slot = cell.next_slot();
  while (slot < bench.next_tick() + 20) {
    slot = cell.next_slot();
  }
  bench.start(slot / 10 * 10 - 6, false);
  EXPECT_FALSE(cell.probe(0));
}

// --- Stepped mode, docs/phy.md 6.5 ---------------------------------------------------------------

// A PUSCH over the whole band in every UL slot of a period that has DM-RS in the file, another TB
// in each of them, and format 0 in the slot before.
class FullUplink {
 public:
  explicit FullUplink(Bench& bench) : bench_(bench) {}

  // slot: number 7 of a frame, with the format 0 in its last symbols.
  void fill_pucch(int64_t slot) {
    const PucchPdu pdu = pucch_of(pucch_, bench_.cell(), 10, 40);
    pucch_handles_.push_back(bench_.add(slot, pdu));
    put_on_air(bench_, slot, pucch_grid(pucch_, bench_.cell(), pdu), 30);
  }
  void fill_pusch(int64_t slot, bool with_small_tb) {
    const ReferenceChannel& channel = with_small_tb ? small_ : large_;
    PuschPdu pdu = channel.pdu(0, true);
    pdu.harq_id = static_cast<uint8_t>(slot % 16);
    pusch_.push_back({.handle = bench_.add(slot, pdu), .channel = &channel});
    put_on_air(bench_, slot, channel.grid(slot, channel.bits(0)), 30);
  }
  void expect_all() const {
    for (const Sent& sent : pusch_) {
      SCOPED_TRACE(testing::Message() << "PUSCH " << sent.handle);
      EXPECT_TRUE(bench_.crc(sent.handle).tb_ok);
      EXPECT_TRUE(bench_.tb(sent.handle) == sent.channel->tb());
    }
    for (const uint32_t handle : pucch_handles_) {
      const UciEntry& uci = *bench_.uci(handle);
      EXPECT_EQ(uci.harq.detection.state, DetState::Present);
      EXPECT_EQ(Bench::bits(uci, uci.harq), pucch_["harq"].unpack_bits());
    }
  }

 private:
  struct Sent {
    uint32_t handle;
    const ReferenceChannel* channel;
  };
  Bench& bench_;
  const ReferenceChannel small_{"A3-12"}, large_{"A4-12"};
  const VectorFile file_ = VectorFile::open("l1/uplink.vec");
  const Case& pucch_ = file_["f0/special_slot"];
  std::vector<Sent> pusch_;
  std::vector<uint32_t> pucch_handles_;
};

// The special slot and three full UL slots at once, in packets as the radio brings them.
void four_ul_slots_in_one_step(const L1Factory& factory) {
  ConfigRequest cell = make_cell({});
  cell.tdd.dl_slots = 6;
  cell.tdd.ul_slots = 3;
  Bench bench(factory, cell, {.rx_packets = 30, .ticks_per_step = 4});
  bench.start(kFirstSlot);
  FullUplink uplink(bench);
  for (const int64_t period : {0, 20}) {
    uplink.fill_pucch(period + 7);
    uplink.fill_pusch(period + 8, period == 0);
    uplink.fill_pusch(period + 9, period != 0);
  }
  for (const int64_t period : {0, 20}) {
    bench.run_until(period + 6);
    bench.run_until(period + 10);  // slots 6 to 9 of the period
  }
  uplink.expect_all();
}

// Full slots in both directions, one tick after the other and four at once: the DL sends what it
// sends without any UL, and the other way round.
void both_directions(const L1Factory& factory) {
  const DownlinkCell cell("20mhz");
  constexpr int64_t kFrame = 1022 * kSlotsPerFrame;
  const std::vector<int64_t> filled = {0, 1, 7, 10, 11, 12};
  for (const uint32_t ticks : {1U, 4U}) {
    SCOPED_TRACE(testing::Message() << ticks << " ticks in a step");
    Bench bench(factory, cell.config(), {.ticks_per_step = ticks});
    bench.start(kFrame - 6);
    for (const int64_t slot : filled) {
      cell.fill(bench, kFrame + slot);
    }
    FullUplink uplink(bench);
    uplink.fill_pucch(kFrame + 7);
    for (const int64_t slot : {8, 9, 18, 19}) {
      uplink.fill_pusch(kFrame + slot, slot % 2 == 0);
    }
    bench.run_until(kFrame + 20);
    uplink.expect_all();
    for (int64_t slot = -6; slot <= 20; ++slot) {
      if (dl_symbols(cell.config().tdd, kFrame + slot) != 0) {
        const bool is_filled = std::ranges::find(filled, slot) != filled.end();
        expect_sent(bench, kFrame + slot,
                    is_filled ? cell.grid(static_cast<uint32_t>(slot)) : cell.state(kFrame + slot));
      }
    }
  }
}

// All that L2 can read of an event; the place of a TB in memory does not belong to it.
std::string describe(const Event& event) {
  std::ostringstream text;
  const PhyIndication& x = event.indication;
  text << event.tick << ' ' << static_cast<int>(event.ring) << ' ' << static_cast<int>(x.type)
       << ' ' << slot_index(x.slot);
  const auto add = [&](const auto&... values) { ((text << ' ' << +values), ...); };
  const auto add_part = [&](const UciPart& part) {
    add(part.bit_offset, part.n_bits, static_cast<int>(part.crc),
        static_cast<int>(part.detection.state), part.detection.margin_db);
  };
  text.precision(9);
  switch (x.type) {
    case PhyIndication::Type::Crc:
      add(x.crc.handle, x.crc.rnti, x.crc.harq_id, x.crc.tb_ok, static_cast<int>(x.crc.pusch.state),
          x.crc.pusch.margin_db, x.crc.deadline_hit, x.crc.n_cb, x.crc.cb_ok_mask,
          x.crc.ldpc_iterations, x.crc.sinr_db, x.crc.rsrp_dbfs, x.crc.rssi_dbfs, x.crc.cfo_hz,
          x.crc.timing_offset_ns);
      break;
    case PhyIndication::Type::RxData:
      add(x.rx_data.handle, x.rx_data.rnti, x.rx_data.harq_id);
      for (const uint8_t byte : event.tb) {
        add(byte);
      }
      break;
    case PhyIndication::Type::Uci:
      add(x.uci.handle, x.uci.rnti, static_cast<int>(x.uci.source), x.uci.sinr_db, x.uci.rssi_dbfs,
          x.uci.timing_offset_ns);
      add_part(x.uci.harq);
      add_part(x.uci.sr);
      add_part(x.uci.csi1);
      add_part(x.uci.csi2);
      for (const uint8_t byte : x.uci.payload) {
        add(byte);
      }
      break;
    case PhyIndication::Type::Rach:
      add(x.rach.start_symbol, x.rach.fd_occasion, x.rach.preamble_index, x.rach.timing_advance,
          x.rach.snr_db, x.rach.power_dbfs);
      break;
    case PhyIndication::Type::Error:
      add(static_cast<int>(x.error.message), static_cast<int>(x.error.code),
          static_cast<int>(x.error.pdu_type), x.error.rnti, x.error.pdu);
      break;
    case PhyIndication::Type::Control:
      add(static_cast<int>(x.control.message), static_cast<int>(x.control.code));
      break;
    case PhyIndication::Type::Slot:
      break;
  }
  return text.str();
}

struct Record {
  std::vector<std::string> events;
  std::vector<std::vector<cs16>> sent;
};

Record run_once(const L1Factory& factory) {
  Record record;
  Bench bench(factory, make_cell({}));
  bench.start(kFirstSlot);
  const PairOfPdus first(bench, 8);
  const PairOfPdus second(bench, 18);
  bench.send_ul_in(18, 21);
  bench.send_dl_in(20, Bench::kNever);
  bench.ul(19).prach.push_back(
      {.format = kPrachFormatA2, .start_symbol = 9, .n_occasions_time = 1, .fd_occasion = 0});
  static_cast<void>(first);
  static_cast<void>(second);
  bench.run_until(22);
  bench.stop();
  for (const Event& event : bench.events()) {
    record.events.push_back(describe(event));
  }
  for (const auto& [slot, sent] : bench.sent()) {
    record.sent.push_back(sent.samples);
  }
  return record;
}

void same_input_same_output(const L1Factory& factory) {
  const Record first = run_once(factory);
  const Record second = run_once(factory);
  EXPECT_EQ(first.events, second.events);
  EXPECT_TRUE(first.sent == second.sent) << "other samples";
}

constexpr std::array<L1Check, 22> kChecks = {{
    {"HarqRecords", Row::UplinkContract, harq_records},
    {"TwoUesOneProcessNumber", Row::UplinkContract, two_ues_with_one_process_number},
    {"ProcessTwiceInASlot", Row::UplinkContract, process_twice_in_a_slot},
    {"RetransmissionOfAnotherTb", Row::UplinkContract, retransmission_of_another_tb},
    {"DecodedCodeBlocksStay", Row::UplinkContract, decoded_code_blocks_stay},
    {"SoftBitsAreProtected", Row::UplinkContract, soft_bits_are_protected},
    {"RowsOfAllTransmissions", Row::UplinkContract, rows_of_all_transmissions},
    {"WrongCrcOfTheTb", Row::UplinkContract, wrong_crc_of_the_tb},
    {"LastHyperframeUplink", Row::UplinkContract, uplink_goes_on_behind_the_last_hyperframe},
    {"DecodingDeadline", Row::UplinkContract, decoding_deadline},
    {"UciBehindTheDeadline", Row::UplinkContract, uci_behind_the_deadline},
    {"LateRequests", Row::UplinkContract, late_ul_requests},
    {"LateRequestsAndRecords", Row::UplinkContract, late_requests_and_records},
    {"EarlyDue", Row::UplinkContract, request_with_an_early_due},
    {"InvalidUlPdus", Row::UplinkContract, invalid_ul_pdus},
    {"LostSamples", Row::UplinkContract, lost_samples},
    {"EmptyPool", Row::UplinkContract, empty_pool},
    {"StopWithOpenRequests", Row::UplinkContract, stop_with_open_requests},
    {"RecordsEndWithTheCell", Row::UplinkContract, records_end_with_the_cell},
    {"FourUlSlotsInOneStep", Row::UplinkContract, four_ul_slots_in_one_step},
    {"BothDirections", Row::UplinkContract, both_directions},
    {"SameInputSameOutput", Row::UplinkContract, same_input_same_output},
}};

}  // namespace

std::span<const L1Check> uplink_contract_checks() noexcept { return kChecks; }

}  // namespace gstack::phy::backend
