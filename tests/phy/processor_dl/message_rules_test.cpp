// What CpuL1 does with a message that is wrong as a whole or in one of its parts (docs/phy.md 6.4).
// Bench checks that no other error comes and that every right to a TB comes back; the grids are
// those of tests/vectors/l1.

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

#include "phy/api/l1.h"
#include "tests/phy/backend/bench.h"
#include "tests/phy/backend/downlink_cell.h"

namespace gstack::phy::backend {
namespace {

constexpr BenchOptions kDownlinkOnly{.is_downlink_only = true};
constexpr int64_t kFrame = 1022 * kSlotsPerFrame;
constexpr int64_t kLead = 6;  // from the first slot of the cell to the frame

L1Factory cpu_l1() {
  return {.name = "cpu", .make = [](const L1Options& options) { return make_l1("cpu", options); }};
}

// Makes the list claim to have n elements, more than there is room for.
template <class T, size_t N>
void claim_size(StaticVector<T, N>& list, uint32_t n) {
  constexpr size_t kSizeAt = (N * sizeof(T) + 3) / 4 * 4;  // behind the storage
  std::memcpy(reinterpret_cast<std::byte*>(&list) + kSizeAt, &n, sizeof n);
  ASSERT_EQ(list.size(), n);
}

class MessageRules : public testing::Test {
 protected:
  MessageRules() : cell("20mhz"), bench(cpu_l1(), cell.config(), kDownlinkOnly) {
    bench.start(kFrame - kLead);
  }

  // The message for a slot of the frame, with all that the vectors have for it.
  DlSlotRequest& filled(int64_t slot) {
    cell.fill(bench, kFrame + slot);
    return bench.dl(kFrame + slot);
  }
  void expect_error(int64_t slot, MessageId message, ErrorCode code) {
    bench.expect({.slot = kFrame + slot, .message = message, .code = code});
  }
  void expect_grid(int64_t slot, const Grid& grid) {
    bench.run_until(kFrame + slot + 1);
    expect_sent(bench, kFrame + slot, grid);
  }
  // Only what L1 sends by itself.
  void expect_state(int64_t slot) { expect_grid(slot, cell.state(kFrame + slot)); }

  DownlinkCell cell;
  Bench bench;
};

// CCE 10 and CCEs 12 to 15 of the CORESET in slot 1: two symbols, not interleaved, 3 RBs each.
void clear_ul_grants_of_slot_1(Grid& grid) {
  constexpr size_t kRbs = 3;
  clear(grid, 0, 2, 10 * kRbs, 11 * kRbs);
  clear(grid, 0, 2, 12 * kRbs, 16 * kRbs);
}

// --- MsgSlotErr: nothing of the message is sent, the UL grants included -------------------------

struct Malformed {
  const char* name;
  int64_t slot;
  void (*make)(DlSlotRequest&);
};

constexpr auto kMalformed = std::to_array<Malformed>({
    {"TwoSsbs", 0, [](DlSlotRequest& m) { claim_size(m.dl_tti.ssb, 2); }},
    {"FourCoresets", 1, [](DlSlotRequest& m) { claim_size(m.dl_tti.pdcch, 4); }},
    {"SeventeenDcis", 1, [](DlSlotRequest& m) { claim_size(m.dl_tti.pdcch[0].dci, 17); }},
    {"NinePdschs", 1, [](DlSlotRequest& m) { claim_size(m.dl_tti.pdsch, 9); }},
    {"NineReservedRes", 11, [](DlSlotRequest& m) { claim_size(m.dl_tti.pdsch[0].reserved, 9); }},
    {"FiveCsiRs", 12, [](DlSlotRequest& m) { claim_size(m.dl_tti.csi_rs, 5); }},
    {"HugeSize", 1, [](DlSlotRequest& m) { claim_size(m.dl_tti.pdsch, UINT32_MAX); }},
    // Slot 7 has 6 DL symbols.
    {"PdschBehindTheDl", 7, [](DlSlotRequest& m) { m.dl_tti.pdsch[0].n_symbols = 5; }},
    {"PdcchBehindTheDl", 7, [](DlSlotRequest& m) { m.dl_tti.pdcch[0].start_symbol = 5; }},
    {"CsiRsBehindTheDl", 7,
     [](DlSlotRequest& m) {
       CsiRsPdu csi_rs{};
       csi_rs.type = kCsiRsNonZeroPower;
       csi_rs.l0 = 6;
       m.dl_tti.csi_rs.push_back(csi_rs);
     }},
});

class MalformedMessage : public MessageRules, public testing::WithParamInterface<Malformed> {};
INSTANTIATE_TEST_SUITE_P(Phy, MalformedMessage, testing::ValuesIn(kMalformed),
                         [](const testing::TestParamInfo<Malformed>& test) {
                           return std::string(test.param.name);
                         });

TEST_P(MalformedMessage, LeavesTheSlotToL1) {
  GetParam().make(filled(GetParam().slot));
  expect_error(GetParam().slot, MessageId::DlTti, ErrorCode::MsgSlotErr);
  expect_state(GetParam().slot);
  // The next message is not affected.
  filled(20 + 1);
  expect_grid(20 + 1, cell.grid(1));
}

// Nothing is sent for it, so it may lie anywhere.
TEST_F(MessageRules, ZeroPowerCsiRsBehindTheDl) {
  CsiRsPdu gap{};
  gap.type = kCsiRsZeroPower;
  gap.l0 = 6;
  filled(7).dl_tti.csi_rs.push_back(gap);
  expect_grid(7, cell.grid(7));
}

// The error names the place in the list.
TEST_F(MessageRules, SecondCsiRsIsInvalid) {
  DlSlotRequest& message = bench.dl(kFrame + 2);
  CsiRsPdu csi_rs{};
  csi_rs.type = kCsiRsZeroPower;
  message.dl_tti.csi_rs.push_back(csi_rs);
  csi_rs.type = kCsiRsNonZeroPower;  // but without resource blocks
  message.dl_tti.csi_rs.push_back(csi_rs);
  bench.expect({.slot = kFrame + 2,
                .message = MessageId::DlTti,
                .code = ErrorCode::InvalidPdu,
                .pdu_type = PduType::CsiRs,
                .rnti = 0,
                .pdu = 1});
  expect_state(2);
}

// --- Parts of the message -----------------------------------------------------------------------

TEST_F(MessageRules, TooManyUlGrants) {
  claim_size(filled(1).ul_dci.pdcch, 4);
  expect_error(1, MessageId::UlDci, ErrorCode::UlDciErr);
  Grid expected = cell.grid(1);
  clear_ul_grants_of_slot_1(expected);
  expect_grid(1, expected);
}

TEST_F(MessageRules, TooManyDcisWithUlGrants) {
  claim_size(filled(1).ul_dci.pdcch[0].dci, 17);
  expect_error(1, MessageId::UlDci, ErrorCode::UlDciErr);
  Grid expected = cell.grid(1);
  clear_ul_grants_of_slot_1(expected);
  expect_grid(1, expected);
}

TEST_F(MessageRules, UlGrantBehindTheDl) {
  DlSlotRequest& message = filled(7);
  message.ul_dci.pdcch.push_back(message.dl_tti.pdcch[0]);
  message.ul_dci.pdcch[0].start_symbol = 5;
  expect_error(7, MessageId::UlDci, ErrorCode::UlDciErr);
  expect_grid(7, cell.grid(7));
}

// One error for a part, however much is wrong with it.
TEST_F(MessageRules, PartsOfAnotherSlotAreNotLookedAt) {
  DlSlotRequest& message = filled(1);
  message.ul_dci.slot = message.tx_data.slot = slot_point(kFrame + 2);
  claim_size(message.ul_dci.pdcch, 4);
  message.tx_data.tbs[0].pdu_index = 77;
  expect_error(1, MessageId::UlDci, ErrorCode::InvalidSfn);
  expect_error(1, MessageId::TxData, ErrorCode::InvalidSfn);
  Grid expected = cell.grid(1);
  clear_ul_grants_of_slot_1(expected);
  clear(expected, 2, 14, 0, 51);
  expect_grid(1, expected);
}

// L2 fills them in only with an UL grant or a PDSCH (docs/phy.md 6.2).
TEST_F(MessageRules, EmptyPartsNeedNoSlot) {
  DlSlotRequest& message = bench.dl(kFrame + 2);
  message.ul_dci.slot = message.tx_data.slot = {};
  expect_state(2);
}

TEST_F(MessageRules, TooManyTbs) {
  claim_size(filled(1).tx_data.tbs, 9);
  expect_error(1, MessageId::TxData, ErrorCode::TxErr);
  Grid expected = cell.grid(1);
  clear(expected, 2, 14, 0, 51);
  expect_grid(1, expected);
}

TEST_F(MessageRules, TwoTbsForOnePdsch) {
  filled(1).tx_data.tbs[5].pdu_index = 4;
  expect_error(1, MessageId::TxData, ErrorCode::TxErr);
  Grid expected = cell.grid(1);
  clear(expected, 2, 14, 30, 36);
  expect_grid(1, expected);
}

TEST_F(MessageRules, TwoPdschsForOneTb) {
  DlSlotRequest& message = filled(1);
  message.dl_tti.pdsch[5].pdu_index = 4;
  message.tx_data.tbs[5].pdu_index = 77;
  expect_error(1, MessageId::TxData, ErrorCode::TxErr);
  Grid expected = cell.grid(1);
  clear(expected, 2, 14, 30, 36);
  expect_grid(1, expected);
}

TEST_F(MessageRules, TbOfAnotherSize) {
  DlSlotRequest& message = filled(1);
  ++message.dl_tti.pdsch[2].tb_size_bytes;
  message.dl_tti.pdsch[7].tb_size_bytes = 0;
  expect_error(1, MessageId::TxData, ErrorCode::TxErr);
  Grid expected = cell.grid(1);
  clear(expected, 2, 14, 12, 18);
  clear(expected, 2, 14, 42, 48);
  expect_grid(1, expected);
}

// --- SsbPdu -------------------------------------------------------------------------------------

TEST_F(MessageRules, SsbPduForABlockThatIsNotInTheSlot) {
  const auto expect_invalid = [&](int64_t slot) {
    bench.expect({.slot = kFrame + slot,
                  .message = MessageId::DlTti,
                  .code = ErrorCode::InvalidPdu,
                  .pdu_type = PduType::Ssb});
  };
  // The vectors have the other MIB from SFN 2 on, so in SFN 0 the first one must be on air.
  bench.dl(kFrame + 40).dl_tti.ssb[0] = {.block_index = 1, .mib = cell.other_mib()};
  expect_invalid(40);
  bench.dl(kFrame + 41).dl_tti.ssb.push_back({.block_index = 0, .mib = cell.other_mib()});
  expect_invalid(41);
  expect_state(40);
  expect_state(41);
  bench.dl(kFrame + 80).dl_tti.ssb[0] = {.block_index = 0, .mib = cell.other_mib()};
  expect_state(80);
  // An index beyond the bit mask.
  bench.dl(kFrame + 120).dl_tti.ssb[0] = {.block_index = 200, .mib = cell.config().ssb.mib};
  expect_invalid(120);
  expect_state(120);
}

// A Config brings a MIB of its own, whatever the messages of the cell before have said.
TEST_F(MessageRules, MibOfANewConfig) {
  bench.dl(kFrame).dl_tti.ssb[0].mib = cell.other_mib();
  bench.run_until(kFrame + 3);
  bench.stop();
  bench.start(kFrame + 30);
  bench.send_dl_in(kFrame + 40, Bench::kNever);
  expect_state(40);
}

// The MIB of a message that is refused does not count either.
TEST_F(MessageRules, MibOfARefusedMessage) {
  DlSlotRequest& message = bench.dl(kFrame + 40);
  message.dl_tti.ssb[0].mib = cell.other_mib();
  claim_size(message.dl_tti.pdcch, 4);
  expect_error(40, MessageId::DlTti, ErrorCode::MsgSlotErr);
  expect_state(40);
}

}  // namespace
}  // namespace gstack::phy::backend
