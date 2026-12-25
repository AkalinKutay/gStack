#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "common/buffer/pool.h"
#include "common/types.h"
#include "ran/api/interfaces.h"
#include "ran/rlc/am_entity.h"
#include "ran/rlc/block_shares.h"
#include "ran/rlc/status_budget.h"
#include "ran/rlc/tx_sdu_pool.h"
#include "ran/rlc/um_entity.h"

namespace gstack::ran {

struct RlcSizes {
  uint32_t entities = kMaxUe * kMaxLc;      // AM
  uint32_t um_entities = kMaxUe * kMaxDrb;  // UM; an SRB is always AM
  // SDUs of one entity between the first unacknowledged one and the last one sent; a power of two
  // (ran-protocols.md 3.5).
  uint32_t am_window = 8192;
  // Blocks that can hold a DL SDU: all of pkt_up, pkt_up_large, pkt_cp and pkt_cp_large (9.1).
  uint32_t dl_sdus = 16384 + 512 + 1024 + 128;
  // Blocks of the two pools given to the factory, pkt_slot and pkt_slot_large (9.1). src/gnb makes
  // the pools with these numbers.
  uint32_t assembly_blocks = 4096 + 2576;
  uint32_t assembly_large_blocks = 128 + 344;
  // How many of them SDUs may hold that are not complete; the UEs share them (3.5). The others are
  // for complete SDUs on their way through ran-up and ran-cp: without them a UE whose SDUs wait for
  // their turn in PDCP would take the shares of the others. A pool that is smaller than its share,
  // as in tests, has none for them.
  uint32_t assembly_share = 4096;
  uint32_t assembly_large_share = 128;
};

namespace rlc {

inline constexpr uint32_t kNoEntity = 0xFFFFFFFF;

// The entities of one mode, allocated at start-up.
template <class Entity>
class EntityStore {
 public:
  explicit EntityStore(uint32_t count)
      : count_(count), entities_(std::make_unique<Entity[]>(count)), free_(count) {
    for (uint32_t i = 0; i < count; ++i) {
      free_[i] = count - 1 - i;
    }
  }

  // kNoEntity: none is left.
  GSTACK_RT uint32_t take() noexcept {
    if (free_.empty()) {
      return kNoEntity;
    }
    const uint32_t index = free_.back();
    free_.pop_back();
    return index;
  }
  GSTACK_RT Entity& operator[](uint32_t index) noexcept { return entities_[index]; }

  // false: it is not one of these. dynamic_cast has no place in the slot path, but the address
  // shows whose entity it is.
  GSTACK_RT bool close(IRlcEntity* entity) noexcept {
    const size_t index =
        (reinterpret_cast<uintptr_t>(entity) - reinterpret_cast<uintptr_t>(entities_.get())) /
        sizeof(Entity);
    if (index >= count_) {
      return false;
    }
    Entity& own = entities_[index];
    GSTACK_ASSERT(&own == entity && own.is_open() && "close() of an entity that is not open");
    own.close();
    free_.push_back(static_cast<uint32_t>(index));
    return true;
  }

 private:
  const uint32_t count_;
  std::unique_ptr<Entity[]> entities_;
  std::vector<uint32_t> free_;  // never grows beyond its first size
};

}  // namespace rlc

// The RLC of ran-slot. All memory is allocated here, at start-up. The buffer pools outlive it.
//
// An SDU that is acknowledged, or in UM sent or discarded, or whose entity is re-established or
// closed, leaves RLC at once, but its buffer right is dropped in one of the next ticks of any
// entity (TxSduPool). Meanwhile PDCP may give the same block again.
class RlcFactory final : public IRlcFactory {
 public:
  // assembly, assembly_large: pkt_slot and pkt_slot_large
  RlcFactory(const RlcSizes& sizes, BufferPool& assembly, BufferPool& assembly_large);
  ~RlcFactory() override;

  GSTACK_RT IRlcEntity* open(const BearerId& bearer, const RlcConfig& config,
                             IRlcSink& sink) noexcept override;
  GSTACK_RT void close(IRlcEntity* entity) noexcept override;

 private:
  const RlcSizes sizes_;
  // For the bearers of both modes
  rlc::BlockShares assembly_, assembly_large_;
  rlc::TxSduPool dl_sdus_;

  rlc::StatusBudget status_budget_;
  AlignedVector<rlc::TxGroup> windows_;
  rlc::EntityStore<rlc::AmEntity> am_;
  rlc::EntityStore<rlc::UmEntity> um_;
};

}  // namespace gstack::ran
