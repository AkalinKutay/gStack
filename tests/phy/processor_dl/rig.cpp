#include "tests/phy/processor_dl/rig.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <bit>
#include <new>
#include <stdexcept>
#include <utility>

#include "phy/common/tb_size.h"
#include "phy/ldpc/segmentation.h"
#include "tests/phy/backend/bench.h"
#include "tests/phy/backend/messages_from_vectors.h"

namespace gstack::phy::test {
namespace {

constexpr uint32_t kBlockBytes = 16'384;  // docs/phy.md 6.1

std::unique_ptr<BufferPool> make_pool(const char* name, std::span<std::byte> memory) {
  Result<std::unique_ptr<BufferPool>> pool =
      BufferPool::create(name, kBlockBytes, Rig::kTbBlocks, memory);
  if (!pool) {
    throw std::runtime_error(pool.error().message);
  }
  return std::move(pool).value();
}

}  // namespace

PdschPdu make_pdsch(const ConfigRequest& cell, const PdschShape& shape, uint16_t pdu_index) {
  PdschPdu pdu{};
  pdu.rnti = static_cast<uint16_t>(0x4601 + pdu_index);
  pdu.pdu_index = pdu_index;
  pdu.new_data = true;
  pdu.bwp_start_crb = cell.offset_to_carrier;
  pdu.bwp_size = cell.carrier_n_rb;
  pdu.qam_order = shape.qam_order;
  pdu.code_rate_x10240 = shape.code_rate_x10240;
  // N_info of the largest TB of the BWP, TS 38.212 5.4.2.1, as in tests/phy/pdsch.
  pdu.tbs_lbrm_bytes = (cell.carrier_n_rb > 66 ? 122'976U : 75'792U) / 8;
  pdu.data_scrambling_id = cell.phys_cell_id;
  pdu.n_layers = 1;
  pdu.dmrs_symbol_mask = shape.dmrs_symbol_mask;
  pdu.dmrs_type = kDmrsType1;
  pdu.dmrs_scrambling_id = cell.phys_cell_id;
  pdu.n_cdm_groups_no_data = 2;
  pdu.dmrs_ports = 1;
  pdu.freq.type = kFreqAllocRange;
  pdu.freq.start_vrb = shape.start_rb;
  pdu.freq.n_vrb = shape.n_rb;
  pdu.vrb_bundle_size = 2;
  pdu.start_symbol = shape.start_symbol;
  pdu.n_symbols = shape.n_symbols;
  pdu.rate_match_ssb = true;
  const auto n_dmrs = static_cast<uint32_t>(std::popcount(shape.dmrs_symbol_mask));
  const uint32_t n_re = std::min(12 * (shape.n_symbols - n_dmrs), kMaxTbsRePerPrb) * shape.n_rb;
  const uint32_t bits = expected_tb_bits(n_re, shape.code_rate_x10240, shape.qam_order);
  pdu.tb_size_bytes = bits / 8;
  pdu.ldpc_base_graph = select_base_graph(bits, shape.code_rate_x10240);
  return pdu;
}

PdcchPdu make_coreset(const ConfigRequest& cell, uint8_t n_symbols) {
  PdcchPdu pdu{};
  pdu.bwp_start_crb = cell.offset_to_carrier;
  pdu.bwp_size = cell.carrier_n_rb;
  pdu.n_symbols = n_symbols;
  const uint32_t groups = cell.carrier_n_rb / 6U;
  pdu.freq_domain_bitmap = ((uint64_t{1} << groups) - 1) << (45 - groups);
  pdu.cce_reg_mapping = kCceRegNonInterleaved;
  pdu.reg_bundle_size = 6;
  pdu.coreset_type = kCoresetOther;
  pdu.precoder_granularity = kPrecoderRegBundle;
  return pdu;
}

DciPdu make_dci(const ConfigRequest& cell, uint8_t cce_index, uint8_t aggregation_level) {
  DciPdu dci{};
  dci.rnti = 0x4601;
  dci.scrambling_id = cell.phys_cell_id;
  dci.cce_index = cce_index;
  dci.aggregation_level = aggregation_level;
  dci.payload_bits = 44;
  dci.payload = {0x5A, 0x3C, 0x96, 0x0F, 0x71, 0x80};
  return dci;
}

Rig::Rig(const ConfigRequest& config, SlotClock::Mode mode)
    : cell(config),
      clock(mode, config.sample_rate_hz, 15U * config.fft_size, 0),
      rx_samples(size_t{kRingSlots} * 15 * config.fft_size * config.n_rx),
      tx_samples(size_t{kRingSlots} * 15 * config.fft_size),
      slot_samples_(15U * config.fft_size),
      plan_(backend::make_test_plan()),
      tb_dl_memory_(BufferPool::required_bytes(kBlockBytes, kTbBlocks)),
      tb_ul_memory_(BufferPool::required_bytes(kBlockBytes, kTbBlocks)),
      tb_dl_(make_pool("tb_dl", tb_dl_memory_)),
      tb_ul_(make_pool("tb_ul", tb_ul_memory_)) {
  tb_dl_->bind_owner();
}

Rig::~Rig() { EXPECT_EQ(blocks_in_use(), 0U) << "blocks of tb_dl that L1 has not given back"; }

L1Options Rig::options(bool realtime) const noexcept {
  L1Options options = backend::Bench::limits_of(cell);
  options.realtime = realtime;
  options.threads = &plan_;
  return options;
}

L1Ports Rig::ports() noexcept {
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
          .tb_dl = *tb_dl_,
          .tb_ul = *tb_ul_,
          .clock = clock,
          .ran_slot = ran_slot,
          .radio_tx = radio_tx,
          .running = running};
}

void Rig::set_time(int64_t slot, int64_t us) noexcept {
  const int64_t samples_per_ms = cell.sample_rate_hz / 1'000;
  clock.observe(slot_start_sample(slot, slot_samples_) + samples_per_ms * us / 1'000);
}

DlSlotRequest Rig::empty_message(int64_t slot) const {
  DlSlotRequest request{};
  request.dl_tti.slot = request.ul_dci.slot = request.tx_data.slot = slot_point(slot);
  // The first block of a half frame with a period of 20 ms.
  if (slot % 40 == 0) {
    request.dl_tti.ssb.push_back({.block_index = 0, .mib = cell.ssb.mib});
  }
  return request;
}

DlSlotRequest Rig::message(int64_t slot) {
  DlSlotRequest request = empty_message(slot);
  PdcchPdu coreset = make_coreset(cell, 2);
  coreset.dci.push_back(make_dci(cell, 0, 4));
  request.dl_tti.pdcch.push_back(coreset);
  coreset.dci[0] = make_dci(cell, 8, 4);
  request.ul_dci.pdcch.push_back(coreset);

  const bool is_special = backend::dl_symbols(cell.tdd, slot) != 0x3FFF;
  const PdschPdu pdsch = make_pdsch(cell,
                                    {.start_rb = 40,
                                     .n_rb = 8,
                                     .start_symbol = 2,
                                     .n_symbols = is_special ? uint8_t{4} : uint8_t{12},
                                     .dmrs_symbol_mask = 1U << 2,
                                     .qam_order = 4,
                                     .code_rate_x10240 = 4'900},
                                    0);
  request.dl_tti.pdsch.push_back(pdsch);
  BufferPtr tb = acquire_tb();
  std::ranges::fill(tb.bytes(), uint8_t{0x5A});
  tb.set_window(0, pdsch.tb_size_bytes);
  request.tx_data.tbs.push_back({.pdu_index = pdsch.pdu_index, .tb = tb.release()});
  return request;
}

BufferPtr Rig::acquire_tb() {
  BufferPtr tb = tb_dl_->try_acquire();
  if (!tb) {
    throw std::runtime_error("tb_dl is empty");
  }
  return tb;
}

void Rig::write(const DlSlotRequest& message) {
  if (!phy_dl.try_push(message)) {
    throw std::runtime_error("phy_dl is full");
  }
}

size_t Rig::blocks_in_use() const {
  const std::span<std::byte> memory = tb_dl_->memory();
  const size_t stride = memory.size() / kTbBlocks;
  size_t used = 0;
  for (size_t i = 0; i < kTbBlocks; ++i) {
    const auto* const block = std::launder(reinterpret_cast<BufferBlock*>(&memory[i * stride]));
    used += block->refs.load(std::memory_order_acquire) != 0 ? 1U : 0U;
  }
  return used;
}

std::vector<TxSlot> Rig::take_tx_slots() {
  std::vector<TxSlot> slots;
  for (TxSlot slot{}; tx_slot.try_pop(slot);) {
    slots.push_back(slot);
  }
  return slots;
}

std::vector<PhyIndication> Rig::take_dl_indications() {
  std::vector<PhyIndication> indications;
  for (PhyIndication indication{}; ind_dl.try_pop(indication);) {
    indications.push_back(indication);
  }
  return indications;
}

}  // namespace gstack::phy::test
