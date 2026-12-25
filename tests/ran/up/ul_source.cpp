#include "tests/ran/up/ul_source.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <utility>

namespace gstack::ran::test {

UlSource::UlSource(size_t ues, const Options& options)
    : block_bytes_(options.block_bytes),
      factory_(make_drb_pdcp_factory(
          PdcpSide::Ue, {.out = *pdus_, .packets = *packets_, .large_packets = *large_packets_},
          {.drbs = ues * options.drbs, .tx_sdus = 40'000})),
      transport_(16'384, options.transport_blocks),
      small_(2304, options.small_blocks),
      large_(9344, options.large_blocks) {
  ues_.resize(ues);
  for (size_t ue = 0; ue < ues; ++ue) {
    for (size_t drb = 0; drb < options.drbs; ++drb) {
      const UpCommand add = add_drb_command(ue, drb, options.integrity);
      ues_[ue].drbs.push_back(factory_->open(Loop::bearer(key(ue), add.drb, 1), add.drb_config.pdcp,
                                             add.drb_config.sec, sink_));
    }
  }
}

UpCommand UlSource::add_drb_command(size_t ue, size_t drb, bool integrity) {
  UpCommand add = add_drb(key(ue), kSession, static_cast<DrbId>(kDrb + drb), 1, integrity);
  add.drb_config.sdap.qfi_mask = uint64_t{1} << (kQfi + drb);
  return add;
}

UlSource::~UlSource() {
  for (const Ue& ue : ues_) {
    for (const DrbPdcp& drb : ue.drbs) {
      factory_->close(drb);
    }
  }
}

BufferPtr UlSource::Store::take() {
  BufferPtr block = (*pool).try_acquire();
  if (!block) {
    count();  // gives back what nobody has any more
    block = (*pool).try_acquire();
  }
  if (block) {
    taken.push_back(BufferPtr::adopt(block.share()));
  }
  return block;
}

size_t UlSource::Store::count() {
  // acquire: the last access of those who had it comes first.
  std::erase_if(taken, [](const BufferPtr& block) {
    return block.block()->refs.load(std::memory_order_acquire) == 1;
  });
  return taken.size();
}

UlSource::Held UlSource::held() {
  const Held now{.transport = transport_.count(), .small = small_.count(), .large = large_.count()};
  most_held_ = {.transport = std::max(most_held_.transport, now.transport),
                .small = std::max(most_held_.small, now.small),
                .large = std::max(most_held_.large, now.large)};
  return now;
}

RlcRxSdu UlSource::make(size_t ue, size_t bytes, uint64_t stamp, size_t drb) {
  BufferPtr sdu = (bytes < 2160 ? *packets_ : *large_packets_).try_acquire();
  GSTACK_ASSERT(sdu);
  sdu.set_window(64, static_cast<uint32_t>(bytes + 1));
  std::fill(sdu.bytes().begin(), sdu.bytes().end(), uint8_t{0});
  sdu.bytes()[0] = static_cast<uint8_t>(0x80 | (kQfi + drb));  // TS 37.324 V17.0.0 fig. 6.2.2.3-1
  if (bytes >= sizeof(stamp)) {
    std::memcpy(&sdu.bytes()[1], &stamp, sizeof(stamp));
  }
  Ue& from = ues_[ue];
  IPdcpTx& tx = *from.drbs[drb].tx;
  tx.on_sdu(std::move(sdu), 0);
  while (tx.pump(UINT32_MAX) != 0) {
  }
  RlcSdu pdu{};
  GSTACK_ASSERT(pdus_->try_pop(pdu));
  const BufferPtr out = BufferPtr::adopt(pdu.sdu);
  tx.on_status({.type = RlcStatus::Type::Delivered, .bearer = pdu.bearer, .value = pdu.pdcp_sn});

  RlcRxSdu message{.bearer = pdu.bearer, .sdu = {}, .barrier = false};
  const auto size = static_cast<uint32_t>(out.bytes().size());
  BufferPtr assembled;
  const auto next_block = [&] {
    from.block = transport_.take();
    from.used = 0;
    failures_ += from.block ? 0U : 1U;
    return static_cast<bool>(from.block);
  };
  if (!from.block && !next_block()) {
    return message;
  }
  if (from.used + size > block_bytes_) {
    assembled = (size <= 2304 ? small_ : large_).take();
    failures_ += assembled ? 0U : 1U;
    uint32_t left = size - (block_bytes_ - from.used);
    while (next_block() && left > block_bytes_) {
      left -= block_bytes_;
    }
    from.used = left;
    if (!assembled || !from.block) {
      return message;
    }
  }
  const BufferView view =
      assembled ? BufferView(assembled, 0, size) : BufferView(from.block, from.used, size);
  from.used += assembled ? 0 : size;
  std::copy_n(out.bytes().data(), size, view.bytes().data());
  message.sdu = view.share();
  return message;
}

}  // namespace gstack::ran::test
