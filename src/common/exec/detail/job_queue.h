#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>

#include "common/types.h"

namespace gstack::detail {

// Queues of a worker pool: one per worker, filled by a single submitting thread (phy.md 5.4). The
// owner takes jobs from the front, the other workers from both ends. Job number n of a queue lies
// in cell n mod kDepth; the number never repeats, so whoever changes the state of a cell from "job
// n is ready" to "job n is taken" has exactly that job, whatever happened to the cell meanwhile.
//
// Key is what a worker has to know before it decides to take a job: 64-bit words. Sync:
// common/buffer/detail/sync.h.
template <class Sync, class Key, class Job, size_t kWorkers, size_t kDepth>
class JobQueues {
  static_assert(std::has_single_bit(kDepth));
  static_assert(std::is_trivially_copyable_v<Key> && sizeof(Key) % sizeof(uint64_t) == 0);

 public:
  using Tickets = std::array<uint64_t, kWorkers>;

  // --- Submitting thread ---

  // Number of the next job of each queue.
  Tickets ends() const noexcept {
    Tickets result{};
    for (size_t w = 0; w < kWorkers; ++w) {
      result[w] = queues_[w].tail.load(std::memory_order_relaxed);  // relaxed: own index
    }
    return result;
  }

  // Are all published jobs of the queue from `ticket` on gone? If not, the first look usually
  // tells. Whatever a worker wrote before it took one of them is visible afterwards.
  bool all_gone(size_t worker, uint64_t ticket) const noexcept {
    const Queue& queue = queues_[worker];
    const uint64_t tail = queue.tail.load(std::memory_order_relaxed);  // relaxed: own index
    for (ticket = std::max(ticket, oldest(tail)); ticket != tail; ++ticket) {
      // acquire: pairs with the release in claim(). The states of a cell only grow.
      if (queue.cell(ticket).state.load(std::memory_order_acquire) <= taken(ticket)) {
        return false;
      }
    }
    return true;
  }

  // Fills the cell of job `ticket`, which nobody sees before publish(). false: still occupied.
  [[nodiscard]] bool write(size_t worker, uint64_t ticket, const Key& key,
                           const Job& job) noexcept {
    Cell& cell = queues_[worker].cell(ticket);
    // acquire: pairs with the release in claim(); the previous job has been copied out.
    if (cell.state.load(std::memory_order_acquire) != empty(ticket)) {
      return false;
    }
    const auto words = std::bit_cast<KeyWords>(key);
    for (size_t i = 0; i < words.size(); ++i) {
      // relaxed: `state` publishes them. Atomic, because a thief may still look at the old ones.
      cell.key[i].value.store(words[i], std::memory_order_relaxed);
    }
    cell.job.write(job);
    return true;
  }

  // Hands out all jobs written since ends(); new_ends: the tickets behind the last ones.
  void publish(const Tickets& new_ends) noexcept {
    const Tickets old_ends = ends();
    uint32_t count = 0;
    for (size_t w = 0; w < kWorkers; ++w) {
      count += static_cast<uint32_t>(new_ends[w] - old_ends[w]);
    }
    // relaxed: before the states, so that no claim can take the number below zero.
    pending_.fetch_add(count, std::memory_order_relaxed);
    for (size_t w = 0; w < kWorkers; ++w) {
      Queue& queue = queues_[w];
      for (uint64_t ticket = old_ends[w]; ticket != new_ends[w]; ++ticket) {
        // release: the job and its key are complete.
        queue.cell(ticket).state.store(ready(ticket), std::memory_order_release);
      }
      if (new_ends[w] != old_ends[w]) {
        // release: the owner skips a cell below the tail that is not ready, so it must see that
        // the cell is.
        queue.tail.store(new_ends[w], std::memory_order_release);
      }
    }
  }

  // --- Workers ---

  enum class Own : uint8_t { taken, declined, empty };

  // The oldest job of the worker's own queue, unless accept(key) declines it: then it stays the
  // first one.
  template <class Accept>
  [[nodiscard]] Own take_own(size_t worker, const Accept& accept, Job& job) noexcept {
    Queue& queue = queues_[worker];
    const uint64_t first = queue.head.load(std::memory_order_relaxed);  // relaxed: own index
    // acquire: pairs with publish(); every cell below the tail shows ready or a later state.
    const uint64_t tail = queue.tail.load(std::memory_order_acquire);
    uint64_t head = first;
    Own result = Own::empty;
    while (head != tail && result == Own::empty) {
      Cell& cell = queue.cell(head);
      if (is_ready(cell, head)) {
        if (!accept(read_key(cell))) {
          result = Own::declined;
          break;
        }
        if (claim(cell, head, job)) {
          result = Own::taken;
        }
      }
      ++head;  // taken, now or by a thief
    }
    if (head != first) {
      queue.head.store(head, std::memory_order_relaxed);  // relaxed: only a hint for the thieves
    }
    return result;
  }

  enum class End : uint8_t { first, last };

  // Looks at the first or the last job that is not taken of every other queue. Of those that
  // accept(owner, key) agrees to, it takes the one that prefer(key, other key) puts before all
  // others. false also if somebody else was faster.
  template <End kEnd, class Accept, class Prefer>
  [[nodiscard]] bool take_other(size_t worker, const Accept& accept, const Prefer& prefer,
                                Job& job) noexcept {
    Cell* best = nullptr;
    uint64_t best_ticket = 0;
    Key best_key{};
    for (size_t w = 0; w < kWorkers; ++w) {
      if (w == worker) {
        continue;
      }
      Queue& queue = queues_[w];
      // relaxed: the state of a cell decides. An old tail only hides a job until the next look, an
      // old head, for example of an owner that does not get its CPU, only makes the search longer.
      const uint64_t tail = queue.tail.load(std::memory_order_relaxed);
      const uint64_t head = std::max(queue.head.load(std::memory_order_relaxed), oldest(tail));
      for (uint64_t i = 0; head + i < tail; ++i) {
        const uint64_t ticket = kEnd == End::first ? head + i : tail - 1 - i;
        Cell& cell = queue.cell(ticket);
        if (!is_ready(cell, ticket)) {
          continue;
        }
        const Key key = read_key(cell);
        if ((best == nullptr || prefer(key, best_key)) && accept(w, key)) {
          best = &cell;
          best_ticket = ticket;
          best_key = key;
        }
        break;
      }
    }
    return best != nullptr && claim(*best, best_ticket, job);
  }

  // Published jobs that nobody has taken. A worker that saw the submitter's last notification and
  // reads 0 here may sleep: every job is taken, and the next one comes with a notification.
  uint32_t pending() const noexcept {
    return pending_.load(std::memory_order_relaxed);  // relaxed: see above
  }

  // Worker: own queue has no job below this ticket.
  uint64_t head(size_t worker) const noexcept {
    return queues_[worker].head.load(std::memory_order_relaxed);
  }

  JobQueues() noexcept = default;

 private:
  template <class T>
  using Atomic = typename Sync::template Atomic<T>;
  using KeyWords = std::array<uint64_t, sizeof(Key) / sizeof(uint64_t)>;

  struct Word {
    Atomic<uint64_t> value{0};
  };

  struct Cell {
    explicit Cell(uint64_t ticket) noexcept : state(empty(ticket)) {}

    // What a thief reads shares one line, the job itself lies in the next.
    alignas(kCacheLine) Atomic<uint64_t> state;
    Word key[std::tuple_size_v<KeyWords>];
    alignas(kCacheLine) typename Sync::template Slot<Job> job;
  };

  struct Queue {
    Queue() noexcept : Queue(std::make_index_sequence<kDepth>{}) {}
    template <size_t... I>
    explicit Queue(std::index_sequence<I...>) noexcept : cells{Cell(I)...} {}

    Cell& cell(uint64_t ticket) noexcept { return cells[ticket & (kDepth - 1)]; }
    const Cell& cell(uint64_t ticket) const noexcept { return cells[ticket & (kDepth - 1)]; }

    alignas(kCacheLine) Atomic<uint64_t> tail{0};  // written by the submitting thread only
    alignas(kCacheLine) Atomic<uint64_t> head{0};  // written by the owner only
    Cell cells[kDepth];
  };

  // Every job before this one is taken: its cell has been filled again.
  static constexpr uint64_t oldest(uint64_t tail) noexcept { return tail - std::min(tail, kDepth); }

  static constexpr uint64_t empty(uint64_t ticket) noexcept { return 4 * ticket; }
  static constexpr uint64_t ready(uint64_t ticket) noexcept { return 4 * ticket + 1; }
  static constexpr uint64_t taken(uint64_t ticket) noexcept { return 4 * ticket + 2; }

  static bool is_ready(const Cell& cell, uint64_t ticket) noexcept {
    // acquire: pairs with publish(); the key read next belongs to this job or a later one.
    return cell.state.load(std::memory_order_acquire) == ready(ticket);
  }

  static Key read_key(const Cell& cell) noexcept {
    KeyWords words;
    for (size_t i = 0; i < words.size(); ++i) {
      words[i] = cell.key[i].value.load(std::memory_order_relaxed);  // relaxed: see is_ready()
    }
    return std::bit_cast<Key>(words);
  }

  bool claim(Cell& cell, uint64_t ticket, Job& job) noexcept {
    uint64_t state = ready(ticket);
    // acquire: the job written before publish() is visible. relaxed on failure: nothing is read.
    while (!cell.state.compare_exchange_weak(state, taken(ticket), std::memory_order_acquire,
                                             std::memory_order_relaxed)) {
      if (state != ready(ticket)) {
        return false;
      }
    }
    // At once: until then the workers without work keep polling. relaxed: see pending().
    pending_.fetch_sub(1, std::memory_order_relaxed);
    cell.job.read(job);
    // release: the copy is finished before the submitter fills the cell again. The cell is free
    // before the job runs.
    cell.state.store(empty(ticket + kDepth), std::memory_order_release);
    return true;
  }

  Queue queues_[kWorkers];
  alignas(kCacheLine) Atomic<uint32_t> pending_{0};
};

// What a worker tells the submitting thread about itself: busy, or without work, and then up to
// which job of its queue that holds and whether it sleeps.
template <class Sync>
class Presence {
 public:
  // --- The worker ---

  // Before it takes a job, not after: has_no_work() relies on it, and the submitting thread may
  // interrupt the worker right behind the claim.
  void set_busy() noexcept { set(kBusy); }
  void set_idle(uint64_t next_ticket, bool asleep) noexcept {
    set(2 * next_ticket + (asleep ? kAsleep : 0));
  }

  // --- The submitting thread ---

  bool asleep() const noexcept {
    const uint64_t word = word_.load(std::memory_order_relaxed);  // relaxed: a snapshot
    return word != kBusy && (word & kAsleep) != 0;
  }

  // Jobs submitted since the worker said that it is idle count as work, unless they are gone as
  // well. If the worker took one of them itself, it has withdrawn the word before.
  template <class Queues>
  bool has_no_work(const Queues& queues, size_t worker) const noexcept {
    const uint64_t word = word_.load(std::memory_order_relaxed);
    // relaxed for both loads: all_gone() orders the second one behind what the worker wrote.
    return word != kBusy && queues.all_gone(worker, word / 2) &&
           word_.load(std::memory_order_relaxed) / 2 == word / 2;  // it may fall asleep meanwhile
  }

 private:
  static constexpr uint64_t kAsleep = 1, kBusy = UINT64_MAX;

  // Stores changes only: a waiting worker comes by all the time.
  void set(uint64_t word) noexcept {
    if (word_.load(std::memory_order_relaxed) != word) {
      word_.store(word, std::memory_order_relaxed);
    }
  }

  typename Sync::template Atomic<uint64_t> word_{kAsleep};  // threads start without work
};

}  // namespace gstack::detail
