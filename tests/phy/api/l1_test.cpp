#include "phy/api/l1.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>

#include "common/buffer/buffer_ptr.h"

namespace gstack::phy {
namespace {

static_assert(std::is_abstract_v<L1> && std::has_virtual_destructor_v<L1>);
static_assert(std::is_same_v<decltype(&make_l1),
                             Result<std::unique_ptr<L1>> (*)(std::string_view, const L1Options&)>);

// Everything that src/gnb owns (phy.md 6.5).
struct Cell {
  static constexpr uint32_t kSlotSamples = 11'520, kBlockBytes = 16'384, kBlocks = 4;
  static constexpr size_t kSampleRing = size_t{20} * kSlotSamples;

  Cell()
      : tb_dl_memory(BufferPool::required_bytes(kBlockBytes, kBlocks)),
        tb_ul_memory(BufferPool::required_bytes(kBlockBytes, kBlocks)),
        tb_dl(std::move(BufferPool::create("tb_dl", kBlockBytes, kBlocks, tb_dl_memory).value())),
        tb_ul(std::move(BufferPool::create("tb_ul", kBlockBytes, kBlocks, tb_ul_memory).value())) {
    tb_dl->bind_owner();
    tb_ul->bind_owner();
  }

  L1Ports ports() {
    return {.phy_ctl = phy_ctl,
            .phy_dl = phy_dl,
            .phy_ul = phy_ul,
            .ind_rx = ind_rx,
            .ind_ul = ind_ul,
            .ind_dl = ind_dl,
            .rx_chunk = rx_chunk,
            .tx_slot = tx_slot,
            .rx_samples = rx_samples,
            .tx_samples = tx_samples,
            .tb_dl = *tb_dl,
            .tb_ul = *tb_ul,
            .clock = clock,
            .ran_slot = ran_slot,
            .radio_tx = radio_tx,
            .running = running};
  }

  PhyCtlRing phy_ctl;
  PhyDlRing phy_dl;
  PhyUlRing phy_ul;
  IndRxRing ind_rx;
  IndUlRing ind_ul;
  IndDlRing ind_dl;
  RxChunkRing rx_chunk;
  TxSlotRing tx_slot;
  AlignedVector<cs16> rx_samples = AlignedVector<cs16>(kSampleRing);
  AlignedVector<cs16> tx_samples = AlignedVector<cs16>(kSampleRing);
  AlignedVector<std::byte> tb_dl_memory, tb_ul_memory;
  std::unique_ptr<BufferPool> tb_dl, tb_ul;
  SlotClock clock{SlotClock::Mode::stepped, 23'040'000, kSlotSamples, 0};
  Notifier ran_slot{0}, radio_tx;
  std::atomic<bool> running{false};
};

// The least a back end does in stepped mode, for a cell with DL symbols in every slot. Every PDSCH
// comes back as the data of a PUSCH.
class LoopL1 final : public L1 {
 public:
  Result<void> open(const L1Ports& ports) override {
    ports_ = std::make_unique<L1Ports>(ports);
    return {};
  }
  void close() noexcept override { ports_.reset(); }
  Notifier& dl_notifier() noexcept override { return dl_; }
  Notifier& ul_notifier() noexcept override { return ul_; }
  uint32_t dl_budget_us() const noexcept override { return 220; }

  void step(SlotPoint dl_due) noexcept override {
    DlSlotRequest request;
    while (ports_->running.load() && ports_->phy_dl.try_pop(request)) {
      while (slot_distance(request.dl_tti.slot, next_) > 0) {
        send_from_state();
      }
      send();
      loop_back(request);
    }
    while (ports_->running.load() && slot_distance(dl_due, next_) >= 0) {
      send_from_state();
    }
    PhyControlRequest control{};
    while (ports_->phy_ctl.try_pop(control)) {
      GSTACK_ASSERT(control.type == PhyControlRequest::Type::Start);
      next_ = dl_due + 1;
      ports_->running.store(true);
      PhyIndication done{};
      done.type = PhyIndication::Type::Control;
      done.control = {.message = MessageId::Start, .code = ErrorCode::Ok};
      GSTACK_ASSERT(ports_->ind_dl.try_push(done));
      ports_->ran_slot.notify();
    }
  }

 private:
  void send() {
    GSTACK_ASSERT(ports_->tx_slot.try_push({.slot = next_, .time = 0, .tx_active_mask = 0x3FFF}));
    ports_->radio_tx.notify();
    next_ = next_ + 1;
  }
  void send_from_state() {
    PhyIndication late{};
    late.type = PhyIndication::Type::Error;
    late.slot = next_;
    late.error = {.message = MessageId::DlTti,
                  .code = ErrorCode::LateRequest,
                  .pdu_type = PduType::None,
                  .rnti = 0,
                  .pdu = 0};
    GSTACK_ASSERT(ports_->ind_dl.try_push(late));
    send();
  }
  void loop_back(const DlSlotRequest& request) {
    for (const TxTb& entry : request.tx_data.tbs) {
      const BufferPtr sent = BufferPtr::adopt(entry.tb);
      BufferPtr received = ports_->tb_ul.try_acquire();
      const std::span<const uint8_t> bytes = sent.bytes();
      std::copy(bytes.begin(), bytes.end(), received.bytes().begin());
      received.set_window(0, static_cast<uint32_t>(bytes.size()));
      PhyIndication data{};
      data.type = PhyIndication::Type::RxData;
      data.slot = request.dl_tti.slot;
      data.rx_data = {.handle = entry.pdu_index, .rnti = 1, .harq_id = 2, .tb = received.release()};
      GSTACK_ASSERT(ports_->ind_ul.try_push(data));
    }
  }

  std::unique_ptr<L1Ports> ports_;
  Notifier dl_, ul_;
  SlotPoint next_{};
};

// The path of a TB as in the table of phy.md 6.1, seen from L2; the pools abort on a lost right.
TEST(L1, WorksInSteps) {
  Cell cell;
  LoopL1 loop;
  L1& l1 = loop;
  ASSERT_TRUE(l1.open(cell.ports()));
  EXPECT_NE(&l1.dl_notifier(), &l1.ul_notifier());
  const SlotPoint start{.hsfn = 0, .sfn = 1, .slot = 18};

  PhyControlRequest control{};
  control.type = PhyControlRequest::Type::Start;
  ASSERT_TRUE(cell.phy_ctl.try_push(control));
  l1.dl_notifier().notify();
  l1.step(start);
  EXPECT_TRUE(cell.running.load());
  PhyIndication indication{};
  ASSERT_TRUE(cell.ind_dl.try_pop(indication));
  EXPECT_EQ(indication.type, PhyIndication::Type::Control);
  EXPECT_EQ(indication.control.code, ErrorCode::Ok);
  EXPECT_EQ(cell.tx_slot.size(), 0U);

  // No message for the first slot of the cell, one for the second.
  const SlotPoint missing = start + 1;
  const SlotPoint slot = start + 2;
  BufferPtr process = cell.tb_dl->try_acquire();
  process.set_window(0, 3);
  const std::array<uint8_t, 3> tb{0xA5, 0x5A, 0xC3};
  std::copy(tb.begin(), tb.end(), process.bytes().begin());
  DlSlotRequest request;
  request.dl_tti.slot = request.ul_dci.slot = request.tx_data.slot = slot;
  PdschPdu pdsch{};
  pdsch.pdu_index = 7;
  pdsch.tb_size_bytes = 3;
  request.dl_tti.pdsch.push_back(pdsch);
  request.tx_data.tbs.push_back({.pdu_index = 7, .tb = process.share()});
  ASSERT_TRUE(cell.phy_dl.try_push(request));
  l1.step(slot);

  TxSlot sent{};
  ASSERT_TRUE(cell.tx_slot.try_pop(sent));
  EXPECT_EQ(sent.slot, missing);
  ASSERT_TRUE(cell.tx_slot.try_pop(sent));
  EXPECT_EQ(sent.slot, slot);
  EXPECT_FALSE(cell.tx_slot.try_pop(sent));
  ASSERT_TRUE(cell.ind_dl.try_pop(indication));
  EXPECT_EQ(indication.error.code, ErrorCode::LateRequest);
  EXPECT_EQ(indication.slot, missing);

  ASSERT_TRUE(cell.ind_ul.try_pop(indication));
  ASSERT_EQ(indication.type, PhyIndication::Type::RxData);
  EXPECT_EQ(indication.slot, slot);
  EXPECT_EQ(indication.rx_data.handle, 7U);
  const BufferPtr data = BufferPtr::adopt(indication.rx_data.tb);
  ASSERT_EQ(data.bytes().size(), tb.size());
  EXPECT_TRUE(std::equal(tb.begin(), tb.end(), data.bytes().begin()));
  l1.close();
}

}  // namespace
}  // namespace gstack::phy
