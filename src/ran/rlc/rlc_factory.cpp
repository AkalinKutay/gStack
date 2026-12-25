#include "ran/rlc/rlc_factory.h"

#include <algorithm>
#include <bit>

namespace gstack::ran {
namespace {

constexpr uint32_t kLargeBlockBytes = 9344;  // of pkt_slot_large (ran-protocols.md 9.1)

constexpr size_t groups_of(uint32_t window) noexcept { return (size_t{window} + 63) / 64; }

bool holds(const BufferPool& pool, uint32_t block_bytes, uint32_t blocks) noexcept {
  return blocks > 0 && pool.memory().size() >= BufferPool::required_bytes(block_bytes, blocks);
}

}  // namespace

RlcFactory::RlcFactory(const RlcSizes& sizes, BufferPool& assembly, BufferPool& assembly_large)
    : sizes_(sizes),
      assembly_(assembly, std::min(sizes.assembly_share, sizes.assembly_blocks)),
      assembly_large_(assembly_large,
                      std::min(sizes.assembly_large_share, sizes.assembly_large_blocks)),
      dl_sdus_(sizes.dl_sdus),
      windows_(sizes.entities * groups_of(sizes.am_window)),
      am_(sizes.entities),
      um_(sizes.um_entities) {
  GSTACK_ASSERT(std::has_single_bit(sizes.am_window));
  GSTACK_ASSERT(holds(assembly, rlc::kSmallBlockBytes, sizes.assembly_blocks) &&
                holds(assembly_large, kLargeBlockBytes, sizes.assembly_large_blocks) &&
                "RlcSizes with more blocks than the pools have");
}

RlcFactory::~RlcFactory() = default;

IRlcEntity* RlcFactory::open(const BearerId& bearer, const RlcConfig& config,
                             IRlcSink& sink) noexcept {
  const bool um = config.mode == RlcConfig::Mode::Um;
  const uint32_t index = um ? um_.take() : am_.take();
  if (index == rlc::kNoEntity) {
    return nullptr;
  }
  GSTACK_ASSERT(static_cast<size_t>(bearer.ue.index) < kMaxUe);
  const rlc::AssemblyPools assembly{
      .small = &assembly_, .large = &assembly_large_, .ue = bearer.ue.index};
  if (um) {
    um_[index].open({.sdus = &dl_sdus_, .assembly = assembly}, bearer, config, sink);
    return &um_[index];
  }
  const size_t groups = groups_of(sizes_.am_window);
  am_[index].open({.sdus = &dl_sdus_,
                   .window = {windows_.data() + index * groups, groups},
                   .window_sdus = sizes_.am_window,
                   .assembly = assembly,
                   .status_budget = &status_budget_},
                  bearer, config, sink);
  return &am_[index];
}

void RlcFactory::close(IRlcEntity* entity) noexcept {
  const bool closed = am_.close(entity) || um_.close(entity);
  GSTACK_ASSERT(closed && "close() of an entity that open() has not returned");
}

}  // namespace gstack::ran
