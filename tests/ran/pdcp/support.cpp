#include "tests/ran/pdcp/support.h"

#include <algorithm>
#include <utility>

namespace gstack::ran::test {

Pool::Pool(uint32_t block_bytes, uint32_t blocks)
    : memory_(BufferPool::required_bytes(block_bytes, blocks)) {
  auto pool = BufferPool::create("test", block_bytes, blocks, memory_);
  GSTACK_ASSERT(static_cast<bool>(pool));
  pool_ = std::move(pool.value());
  pool_->bind_owner();
}

BufferPtr Pool::buffer(std::span<const uint8_t> bytes, uint32_t headroom) {
  BufferPtr buffer = pool_->try_acquire();
  GSTACK_ASSERT(buffer && "test: the pool is too small");
  buffer.set_window(headroom, static_cast<uint32_t>(bytes.size()));
  std::copy(bytes.begin(), bytes.end(), buffer.bytes().begin());
  return buffer;
}

std::vector<BufferPtr> Pool::drain() {
  std::vector<BufferPtr> all;
  while (BufferPtr buffer = pool_->try_acquire()) {
    all.push_back(std::move(buffer));
  }
  return all;
}

void Sink::on_drb_sdu(const BearerId& bearer, uint32_t count, BufferPtr sdu) noexcept {
  if (drops) {
    return;
  }
  const rt::RtExemption exempt;
  GSTACK_ASSERT(bearer.ue == kUe);
  const std::span<const uint8_t> bytes = sdu.bytes();
  sdus.push_back({.epoch = bearer.epoch, .count = count, .sdu = {bytes.begin(), bytes.end()}});
  if (keep_buffers) {
    buffers.push_back(std::move(sdu));
  }
}

void Sink::on_drb_integrity_failure(const BearerId& bearer, uint32_t count) noexcept {
  const rt::RtExemption exempt;
  GSTACK_ASSERT(bearer.ue == kUe);
  failures.push_back(count);
}

void Sink::on_count_threshold(const BearerId& bearer, uint32_t count) noexcept {
  const rt::RtExemption exempt;
  GSTACK_ASSERT(bearer.ue == kUe);
  thresholds.push_back(count);
}

PdcpConfig am_config() {
  return {.sn_bits = 18,
          .rlc_am = true,
          .status_report_required = false,
          .discard_ms = 150,
          .t_reordering_ms = 80,
          .rohc_max_cid = 0,
          .rohc_rtp = false,
          .rohc_udp = false,
          .sdap_ul_header = false,
          .sdap_dl_header = false};
}

PdcpConfig um_config() {
  PdcpConfig config = am_config();
  config.sn_bits = 12;
  config.rlc_am = false;
  config.discard_ms = 75;
  config.t_reordering_ms = 40;
  return config;
}

SecurityConfig security(NeaId nea, NiaId nia, bool integrity, uint8_t seed) {
  SecurityConfig config{};
  config.nea = nea;
  config.nia = nia;
  config.cipher = true;
  config.integrity = integrity;
  for (uint32_t i = 0; i < 16; ++i) {
    config.k_enc[i] = static_cast<uint8_t>(uint32_t{seed} * 16 + i);
    config.k_int[i] = static_cast<uint8_t>(uint32_t{seed} * 16 + 0x80 + i);
  }
  return config;
}

End::End(const Setup& setup)
    : small(2304, setup.small_blocks), large(9344, setup.large_blocks), setup_(setup) {
  shared_ = std::make_unique<pdcp::DrbShared>(
      setup.side, DrbPdcpResources{.out = *ring, .packets = *small, .large_packets = *large},
      // The only DRB gets half of what is free.
      DrbPdcpLimits{.drbs = 1,
                    .tx_sdus = setup.tx_sdus != 0 ? setup.tx_sdus : 2 * size_t{setup.small_blocks},
                    .tx_large_sdus = 2 * size_t{setup.large_blocks},
                    .rx_copies = setup.rx_copies});
  drb_ = std::make_unique<pdcp::DrbEntity>(*shared_);
  const rt::RtScope scope;
  drb_->open({.bearer = bearer(kEpoch),
              .config = setup.config,
              .sink = &sink,
              .compressor = setup.compressor,
              .first_count = setup.first_count},
             setup.security);
}

End::~End() {
  if (drb_->in_use) {
    const rt::RtScope scope;
    drb_->close();
  }
  take();
}

void End::send(std::span<const uint8_t> sdu, uint32_t arrival_us) {
  BufferPtr buffer = (sdu.size() > 2160 ? large : small).buffer(sdu, 16);
  const rt::RtScope scope;
  drb_->tx.on_sdu(std::move(buffer), arrival_us);
}

size_t End::pump(uint32_t budget) {
  const rt::RtScope scope;
  return drb_->tx.pump(budget);
}

size_t End::pump_all() {
  size_t written = 0;
  for (int idle = 0; idle < kIdleCalls;) {
    const size_t more = pump();
    written += more;
    idle = more == 0 ? idle + 1 : 0;
  }
  return written;
}

std::vector<Pdu> End::take() {
  std::vector<Pdu> pdus;
  for (RlcSdu sdu{}; ring->try_pop(sdu);) {
    const BufferPtr buffer = BufferPtr::adopt(sdu.sdu);
    if (sdu.bearer.epoch != drb_->tx.active_epoch()) {
      ++stale_;
      continue;
    }
    const std::span<const uint8_t> bytes = buffer.bytes();
    pdus.push_back({.epoch = sdu.bearer.epoch,
                    .sn = sdu.pdcp_sn,
                    .arrival_us = sdu.arrival_us,
                    .bytes = {bytes.begin(), bytes.end()}});
  }
  return pdus;
}

std::vector<Pdu> End::take_all() {
  std::vector<Pdu> pdus;
  for (int idle = 0; idle < kIdleCalls;) {
    idle = pump() == 0 ? idle + 1 : 0;
    for (Pdu& pdu : take()) {
      pdus.push_back(std::move(pdu));
    }
  }
  return pdus;
}

void End::receive(std::span<const uint8_t> pdu, uint16_t epoch) {
  BufferPtr block = blocks.buffer(pdu, 64);
  const RlcRxSdu sdu{.bearer = bearer(epoch), .sdu = block.release(), .barrier = false};
  const rt::RtScope scope;
  drb_->rx.on_sdu(sdu);
}

void End::tick(uint64_t now_us) {
  const rt::RtScope scope;
  drb_->rx.tick(now_us);
}

void End::delivered(uint32_t sn) {
  const rt::RtScope scope;
  drb_->tx.on_status(
      {.type = RlcStatus::Type::Delivered, .bearer = bearer(drb_->tx.active_epoch()), .value = sn});
}

void End::fill(uint32_t bytes) {
  const rt::RtScope scope;
  drb_->tx.on_status(
      {.type = RlcStatus::Type::TxFill, .bearer = bearer(drb_->tx.active_epoch()), .value = bytes});
}

void End::reestablish(uint16_t epoch, const SecurityConfig& config) {
  const rt::RtScope scope;
  drb_->tx.reestablish(epoch, config);
  drb_->rx.reestablish(epoch, config);
}

void End::tx_barrier(uint16_t epoch) {
  const rt::RtScope scope;
  drb_->tx.on_status({.type = RlcStatus::Type::Barrier, .bearer = bearer(epoch), .value = 0});
}

void End::rx_barrier(uint16_t epoch) {
  const rt::RtScope scope;
  drb_->rx.on_sdu({.bearer = bearer(epoch), .sdu = {}, .barrier = true});
}

Bytes bytes_of(uint32_t number, size_t size) {
  Bytes bytes(size);
  for (uint32_t i = 0; i < size; ++i) {
    bytes[i] = static_cast<uint8_t>(i < 4 ? number >> (24 - 8 * i) : number * 31 + i * 7);
  }
  return bytes;
}

}  // namespace gstack::ran::test
