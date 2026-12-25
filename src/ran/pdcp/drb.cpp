#include "ran/pdcp/drb.h"

#include <algorithm>
#include <array>
#include <deque>
#include <memory>
#include <utility>

#include "common/types.h"

namespace gstack::ran {
namespace pdcp {
namespace {

// More than kOwnPages for DRBs with a lot of small packets on the way: at 40 MHz 153.9 Mb/s give
// 24k packets of 64 bytes in the 80 ms of t-Reordering, 94 pages.
constexpr size_t kSharedPages = 256;

class DrbFactory final : public IDrbPdcpFactory {
 public:
  DrbFactory(PdcpSide side, const DrbPdcpResources& resources, const DrbPdcpLimits& limits)
      : shared_(side, resources, limits) {
    for (size_t i = 0; i < limits.drbs; ++i) {
      shared_.idle.push_back(&entities_.emplace_back(shared_));
    }
  }

  DrbPdcp open(const BearerId& bearer, const PdcpConfig& config, const SecurityConfig& security,
               IDrbSink& sink) noexcept override {
    DrbEntity* const entity = find_idle();
    if (entity == nullptr) {
      return {.tx = nullptr, .rx = nullptr};
    }
    DrbSetup setup{.bearer = bearer, .config = config, .sink = &sink, .compressor = nullptr};
    if (config.rohc_max_cid != 0) {
      GSTACK_ASSERT(shared_.compressors != nullptr && "this gNB has no ROHC");
      setup.compressor = shared_.compressors->open(config);
      if (setup.compressor == nullptr) {
        return {.tx = nullptr, .rx = nullptr};
      }
    }
    shared_.idle.pop_back();
    entity->open(setup, security);
    return {.tx = &entity->tx, .rx = &entity->rx};
  }

  void close(const DrbPdcp& drb) noexcept override {
    const auto entity = std::find_if(entities_.begin(), entities_.end(),
                                     [&](const DrbEntity& e) { return &e.tx == drb.tx; });
    GSTACK_ASSERT(entity != entities_.end() && entity->in_use &&
                  "close() of a DRB that is not open");
    IHeaderCompressor* const compressor = entity->compressor;
    entity->close();
    if (compressor != nullptr) {
      shared_.compressors->close(compressor);
    }
    Work work;
    (entity->drain(work, true) ? shared_.idle : shared_.draining).push_back(&*entity);
  }

 private:
  // The last one of shared_.idle. If all others still have SDUs of the DRB they were, each of them
  // gives some back in turn, so that one with few does not wait for one with thousands.
  DrbEntity* find_idle() noexcept {
    std::vector<DrbEntity*>& draining = shared_.draining;
    for (size_t i = 0; shared_.idle.empty() && !draining.empty(); ++i) {
      DrbEntity*& entity = draining[i % draining.size()];
      Work some(1000);
      if (entity->drain(some, false)) {
        shared_.idle.push_back(entity);
        entity = draining.back();
        draining.pop_back();
      }
    }
    return shared_.idle.empty() ? nullptr : shared_.idle.back();
  }

  DrbShared shared_;
  std::deque<DrbEntity> entities_;  // never moved
};

}  // namespace

void DlSduPort::push(const RlcSdu& sdu) noexcept {
  GSTACK_ASSERT(ring_.try_push(sdu));
  ++pushed_;
}

TxNodes::TxNodes(size_t count) : nodes_(count) {
  GSTACK_ASSERT(count < kNone);
  for (size_t i = count; i-- > 0;) {
    nodes_[i].next = free_;
    free_ = static_cast<uint32_t>(i);
  }
}

uint32_t TxNodes::take() noexcept {
  const uint32_t node = free_;
  if (node != kNone) {
    free_ = nodes_[node].next;
  }
  return node;
}

void TxNodes::give(uint32_t node) noexcept {
  nodes_[node].sdu.reset();
  nodes_[node].next = free_;
  free_ = node;
}

TxBuffers::TxBuffers(size_t small, size_t large, size_t drbs) noexcept {
  const std::array<size_t, 2> places{small, large};
  for (size_t i = 0; i < parts_.size(); ++i) {
    const size_t with_own = i == 0 ? drbs : std::min<size_t>(drbs, kUsualDrbs);
    GSTACK_ASSERT(places[i] <= UINT32_MAX && kOwn[i] * with_own <= places[i] &&
                  "too few places for the DRBs");
    parts_[i] = {.left = static_cast<uint32_t>(places[i]),
                 .to_own = static_cast<uint32_t>(kOwn[i] * with_own),
                 .usual = kOwn[i] * kUsualDrbs};
  }
}

void TxBuffers::open(Share& share) noexcept {
  for (size_t i = 0; i < parts_.size(); ++i) {
    Part& part = parts_[i];
    part.give_own(share.own[i], std::min({kOwn[i] - share.own[i], part.left, part.to_own}));
  }
}

void TxBuffers::close(Share& share) noexcept {
  for (size_t i = 0; i < parts_.size(); ++i) {
    parts_[i].left += share.own[i];
    parts_[i].to_own += share.own[i];
    share.own[i] = 0;
  }
}

void TxQueue::push(uint32_t node) noexcept {
  nodes_[node].next = TxNodes::kNone;
  if (tail_ == TxNodes::kNone) {
    head_ = node;
  } else {
    nodes_[tail_].next = node;
  }
  tail_ = node;
}

uint32_t TxQueue::pop() noexcept {
  const uint32_t node = head_;
  head_ = nodes_[node].next;
  if (head_ == TxNodes::kNone) {
    tail_ = TxNodes::kNone;
  }
  return node;
}

void TxQueue::append(TxQueue& other) noexcept {
  if (other.head_ == TxNodes::kNone) {
    return;
  }
  if (tail_ == TxNodes::kNone) {
    head_ = other.head_;
  } else {
    nodes_[tail_].next = other.head_;
  }
  tail_ = std::exchange(other.tail_, TxNodes::kNone);
  other.head_ = TxNodes::kNone;
}

DrbShared::DrbShared(PdcpSide own_side, const DrbPdcpResources& resources,
                     const DrbPdcpLimits& limits)
    : side(own_side),
      out(resources.out),
      packets(resources.packets, resources.large_packets),
      compressors(resources.compressors),
      counters(own_side),
      nodes(limits.tx_sdus + limits.tx_large_sdus),
      tx_buffers(limits.tx_sdus, limits.tx_large_sdus, limits.drbs),
      pages(limits.drbs, kSharedPages),
      max_copies(limits.rx_copies),
      scratch{} {
  idle.reserve(limits.drbs);
  draining.reserve(limits.drbs);
}

void DrbShared::drain(Work& work) noexcept {
  for (size_t i = draining.size(); i-- > 0 && !work.done();) {
    work.visit();
    if (draining[i]->drain(work, true)) {
      idle.push_back(draining[i]);
      draining[i] = draining.back();
      draining.pop_back();
    }
  }
}

void DrbEntity::open(const DrbSetup& setup, const SecurityConfig& security) noexcept {
  const PdcpConfig& config = setup.config;
  GSTACK_ASSERT(config.sn_bits == 12 || config.sn_bits == 18);
  GSTACK_ASSERT(setup.bearer.lcid >= drb_lcid(1) && setup.bearer.lcid <= drb_lcid(29));  // 6.8.6
  // An AM DRB would have to keep every SDU uncompressed for a re-establishment (4.5, 4.6).
  GSTACK_ASSERT((setup.compressor == nullptr || !config.rlc_am) && "ROHC is for UM only");
  in_use = true;
  compressor = setup.compressor;
  tx.open(setup, security);
  rx.open(setup, security);
}

void DrbEntity::close() noexcept {
  rx.close();
  tx.close();
  compressor = nullptr;
  in_use = false;
}

}  // namespace pdcp

std::unique_ptr<IDrbPdcpFactory> make_drb_pdcp_factory(PdcpSide side,
                                                       const DrbPdcpResources& resources,
                                                       const DrbPdcpLimits& limits) {
  return std::make_unique<pdcp::DrbFactory>(side, resources, limits);
}

}  // namespace gstack::ran
