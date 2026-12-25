#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

#include "common/rt/rt_path.h"
#include "common/types.h"

namespace gstack::ran::up {

enum class Direction : uint8_t { Dl, Ul };

// epoch counts modulo 2^16.
constexpr bool newer_epoch(uint16_t epoch, uint16_t than) noexcept {
  return static_cast<int16_t>(static_cast<uint16_t>(epoch - than)) > 0;
}

// Which messages of ran-slot a DRB takes (ran-protocols.md 9.5): data by the epoch that is active
// in its direction, a barrier by the ReestablishDrb commands that wait for one.
class Epochs {
 public:
  GSTACK_RT void open(uint16_t epoch) noexcept {
    active_ = {epoch, epoch};
    waiting_.clear();
  }

  // ReestablishDrb. At most two wait: a key refresh, and the re-establishment that made it void.
  GSTACK_RT void await(uint16_t epoch) noexcept {
    GSTACK_ASSERT(newer_epoch(epoch, waiting_.empty() ? newest_active() : last_waiting()) &&
                  "every event has a new epoch");
    GSTACK_ASSERT(!waiting_.full() && "a third ReestablishDrb before Applied");
    waiting_.push_back(epoch);
  }
  bool awaits_barrier() const noexcept { return !waiting_.empty(); }

  GSTACK_RT bool accepts(Direction direction, bool barrier, uint16_t epoch) const noexcept {
    const uint16_t active = active_[index(direction)];
    if (!barrier) {
      return epoch == active;
    }
    for (const uint16_t waiting : waiting_) {
      if (waiting == epoch) {
        return newer_epoch(epoch, active);
      }
    }
    return false;
  }
  // The message is of an epoch that this direction has not reached. If the rule has turned it down
  // with all commands read, ran-cp has not written them in the order of 9.5.
  GSTACK_RT bool is_ahead(Direction direction, uint16_t epoch) const noexcept {
    return newer_epoch(epoch, active_[index(direction)]);
  }

  // The barrier has been accepted; older ones do not come any more.
  GSTACK_RT void pass(Direction direction, uint16_t epoch) noexcept {
    active_[index(direction)] = epoch;
  }

  // dl, ul: what PDCP has reached, which may be later than pass(). Ends the commands that both
  // directions are past and returns the epoch for UpEvent::Applied; nullopt: none has ended.
  GSTACK_RT std::optional<uint16_t> finish(uint16_t dl, uint16_t ul) noexcept {
    const uint16_t reached = newer_epoch(dl, ul) ? ul : dl;
    StaticVector<uint16_t, 2> left;
    for (const uint16_t waiting : waiting_) {
      if (newer_epoch(waiting, reached)) {
        left.push_back(waiting);
      }
    }
    if (left.size() == waiting_.size()) {
      return std::nullopt;
    }
    waiting_ = left;
    return reached;
  }

 private:
  static constexpr size_t index(Direction direction) noexcept {
    return static_cast<size_t>(direction);
  }
  uint16_t last_waiting() const noexcept { return waiting_[waiting_.size() - 1]; }
  uint16_t newest_active() const noexcept {
    return newer_epoch(active_[0], active_[1]) ? active_[0] : active_[1];
  }

  std::array<uint16_t, 2> active_{};
  StaticVector<uint16_t, 2> waiting_;  // the older one first
};

}  // namespace gstack::ran::up
