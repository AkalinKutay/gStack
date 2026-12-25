#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include "common/rt/rt_path.h"
#include "common/types.h"
#include "ran/up/drb_set.h"

namespace gstack::ran::up {

// A FIFO for each DRB. All of them take their elements from one store, which is allocated once; the
// element that was given back last is used first, while it is still in the cache.
template <class T>
class Queues {
 public:
  explicit Queues(size_t capacity) : nodes_(capacity) {
    GSTACK_ASSERT(capacity < kNone);
    for (size_t i = capacity; i-- > 0;) {
      nodes_[i].next = free_;
      free_ = static_cast<uint32_t>(i);
    }
  }

  GSTACK_RT bool full() const noexcept { return free_ == kNone; }
  // The DRBs whose queue is not empty
  GSTACK_RT const DrbSet& waiting() const noexcept { return waiting_; }

  GSTACK_RT void push(size_t place, T value) noexcept {  // not full
    GSTACK_ASSERT(!full());
    const uint32_t node = free_;
    free_ = nodes_[node].next;
    nodes_[node].value = std::move(value);
    nodes_[node].next = kNone;
    Queue& queue = queues_[place];
    if (waiting_.contains(place)) {
      nodes_[queue.tail].next = node;
    } else {
      queue.head = node;
      waiting_.add(place);
    }
    queue.tail = node;
  }
  // Of a queue that is not empty: the element that pop() returns next, and the one pushed last.
  GSTACK_RT T& front(size_t place) noexcept {
    GSTACK_ASSERT(waiting_.contains(place));
    return nodes_[queues_[place].head].value;
  }
  GSTACK_RT const T& back(size_t place) const noexcept {
    GSTACK_ASSERT(waiting_.contains(place));
    return nodes_[queues_[place].tail].value;
  }
  GSTACK_RT T pop(size_t place) noexcept {  // not empty
    GSTACK_ASSERT(waiting_.contains(place));
    Queue& queue = queues_[place];
    const uint32_t node = queue.head;
    queue.head = nodes_[node].next;
    if (queue.head == kNone) {
      waiting_.remove(place);
    }
    nodes_[node].next = free_;
    free_ = node;
    return std::move(nodes_[node].value);
  }

 private:
  static constexpr uint32_t kNone = UINT32_MAX;
  struct Node {
    T value{};
    uint32_t next = kNone;
  };
  struct Queue {
    uint32_t head = kNone, tail = kNone;
  };

  std::vector<Node> nodes_;
  uint32_t free_ = kNone;
  DrbSet waiting_;
  std::array<Queue, kPlaces> queues_{};
};

}  // namespace gstack::ran::up
