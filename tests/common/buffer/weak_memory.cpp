#include "tests/common/buffer/weak_memory.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>
#include <stdexcept>
#include <string_view>
#include <unordered_set>
#include <utility>

namespace gstack::weak {
namespace detail {
namespace {

constexpr size_t kThreads = 5;  // the last one runs `finish`
constexpr size_t kFinisher = kThreads - 1;
constexpr size_t kLocations = 8;
constexpr size_t kMessages = 20;  // per location
constexpr size_t kCells = 24;
constexpr size_t kEvents = 128;  // per thread
constexpr size_t kWorldBytes = 16384;

using EventId = uint16_t;  // thread * 256 + index; the first index is 1
constexpr EventId kInitial = 0xFFFF;

constexpr EventId event_id(size_t thread, size_t index) {
  return static_cast<EventId>(thread * 256 + index);
}
constexpr size_t thread_of(EventId id) { return id / 256; }
constexpr size_t index_of(EventId id) { return id % 256; }

bool acquires(std::memory_order order) {
  return order == std::memory_order_acquire || order == std::memory_order_acq_rel;
}
bool releases(std::memory_order order) {
  return order == std::memory_order_release || order == std::memory_order_acq_rel;
}

// What a thread knows: the events that happen before its next one, and per location the newest
// message (in modification order) that those events wrote or read. Coherence forbids older ones.
struct View {
  std::array<uint8_t, kThreads> clock{};
  std::array<EventId, kLocations> newest{};
};

// First `size` elements are valid. States are copied for every step, so only these are.
template <class T, size_t N>
class Prefix {
 public:
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-member-init): the rest stays uninitialized
  Prefix() noexcept {}
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-member-init)
  Prefix(const Prefix& other) noexcept : size_(other.size_) {
    std::memcpy(bytes_, other.bytes_, size_ * sizeof(T));
  }
  Prefix& operator=(const Prefix&) = delete;

  size_t size() const noexcept { return size_; }
  bool full() const noexcept { return size_ == N; }
  T& operator[](size_t i) noexcept { return *std::launder(reinterpret_cast<T*>(bytes_) + i); }
  const T& operator[](size_t i) const noexcept {
    return *std::launder(reinterpret_cast<const T*>(bytes_) + i);
  }
  void push_back(const T& value) noexcept { new (bytes_ + size_++ * sizeof(T)) T(value); }
  void insert(size_t position, const T& value) noexcept {
    push_back(value);
    for (size_t i = size_ - 1; i > position; --i) {
      (*this)[i] = (*this)[i - 1];
    }
    (*this)[position] = value;
  }

 private:
  static_assert(std::is_trivially_copyable_v<T>);
  size_t size_ = 0;
  alignas(T) std::byte bytes_[N * sizeof(T)];
};

struct Message {
  uint64_t value = 0;
  EventId writer = kInitial;
  bool followed = false;  // a read-modify-write read it: nothing may be inserted behind it
  bool release = false;
  bool carries_view = false;
  View view;  // handed to acquiring readers, valid if carries_view
};

struct Location {
  Prefix<Message, kMessages> order;  // modification order

  size_t position(EventId writer) const {
    size_t i = 0;
    while (order[i].writer != writer) {
      ++i;
    }
    return i;
  }
};

struct Cell {
  uint64_t value = 0;
  EventId writer = kInitial;
  std::array<uint8_t, kThreads> read{};  // index of the last read of every thread
};

struct Futex {
  View view;  // of the last operation on the word: they are totally ordered
  uint8_t sleepers = 0;
  uint64_t history = 0;
};

struct Event {
  uint64_t result = 0;
  const char* file = nullptr;
  int line = 0;
  EventId source = 0;  // message read or, for a store, its predecessor
  Kind kind{};
};

enum class Status : uint8_t { not_started, ready, sleeping, finished };

struct Thread {
  Status status = Status::not_started;
  Operation pending{};
  View view;
  Prefix<Event, kEvents> log;
};

struct State {
  std::array<Thread, kThreads> thread;
  std::array<Location, kLocations> location;
  std::array<Futex, kLocations> futex;
  std::array<Cell, kCells> cell;
  int spurious_left = 0;
  Prefix<EventId, 384> trace;
};

// A state whose threads in `advance` (bit mask) still have to run to their next atomic operation.
struct Unfinished {
  std::unique_ptr<State> state;
  uint32_t advance = 0;
};

uint64_t mix(uint64_t h, uint64_t v) {
  h = (h ^ v) * 0x9E3779B97F4A7C15ULL;
  return h ^ (h >> 32);
}

struct GraphHash {
  uint64_t a = 0x243F6A8885A308D3ULL;
  uint64_t b = 0x13198A2E03707344ULL;
  void add(uint64_t v) {
    a = mix(a, v);
    b = mix(b, v + 0xA4093822299F31D0ULL);
  }
  friend bool operator==(const GraphHash&, const GraphHash&) = default;
};
struct GraphHasher {
  size_t operator()(const GraphHash& h) const noexcept { return h.a; }
};

class Explorer {
 public:
  Explorer(const ErasedProgram& program, const Options& options)
      : program_(program), options_(options) {}

  Result run();

  uint8_t register_object(const uint64_t* initial, bool atomic);
  bool in_setup() const noexcept { return in_setup_; }
  uint64_t perform(const Operation& operation);
  [[noreturn]] void fail(const char* what);

 private:
  void construct_world();
  void explore_all();
  void advance(State& state, size_t thread);
  void replay(State& state, size_t thread);
  void expand(const State& state);
  void step(const State& state, size_t thread);
  void step_wake(const State& state, size_t thread);
  void start_finisher(const State& state);
  bool first_visit(const State& state);
  static std::string describe_trace(const State& state);

  template <class Apply>
  void branch(const State& state, size_t thread, Apply apply);

  static EventId append(State& state, size_t thread, uint64_t result, EventId source);
  void read_message(State& state, size_t thread, uint8_t object, size_t position,
                    std::memory_order order);
  static void write_message(State& state, size_t thread, uint8_t object, size_t position,
                            uint64_t value, EventId writer, std::memory_order order,
                            bool read_modify_write);
  static void join(const State& state, View& into, const View& from);
  uint64_t plain_access(const Operation& operation);
  std::memory_order effective_order(const Operation& operation, bool failure);

  const ErasedProgram& program_;
  const Options& options_;
  Result result_;
  std::unordered_set<GraphHash, GraphHasher> visited_;
  std::vector<std::unique_ptr<State>> stack_;
  std::vector<Unfinished> unfinished_;

  // Replay of one thread.
  alignas(256) std::array<std::byte, kWorldBytes> world_{};
  std::array<void*, 5> exit_{};      // size required by __builtin_setjmp
  const char* violation_ = nullptr;  // in *current_
  std::unique_ptr<State> expanding_;
  bool in_setup_ = false;
  uint8_t atomics_ = 0;
  uint8_t cells_ = 0;
  std::array<const uint64_t*, kLocations> atomic_initial_{};
  std::array<const uint64_t*, kCells> cell_initial_{};
  State* current_ = nullptr;
  size_t running_ = 0;
  size_t cursor_ = 0;
};

Explorer* active = nullptr;

uint8_t Explorer::register_object(const uint64_t* initial, bool atomic) {
  uint8_t& count = atomic ? atomics_ : cells_;
  if (count == (atomic ? kLocations : kCells)) {
    throw std::length_error("weak memory model: too many shared objects");
  }
  (atomic ? atomic_initial_[count] : cell_initial_[count]) = initial;
  return count++;
}

void Explorer::construct_world() {
  atomics_ = 0;
  cells_ = 0;
  in_setup_ = true;
  program_.construct(world_.data());
  in_setup_ = false;
}

// Runs one thread from its start: recorded results are replayed, non-atomic accesses behind them
// are executed at once. Returns if the thread ends, reaches its next atomic operation or violates a
// rule; the last two abandon the replay through exit_.
// A function of its own, without locals: the compiler does not see that the call below can continue
// a second time behind the builtin, and by then may have reused the stack slots of its temporaries.
// The builtin, because the sanitizer runtimes keep records for the library version.
[[gnu::noinline]] void Explorer::advance(State& state, size_t thread) {
  if (__builtin_setjmp(exit_.data()) == 0) {
    replay(state, thread);
  }
}

[[gnu::noinline]] void Explorer::replay(State& state, size_t thread) {
  current_ = &state;
  running_ = thread;
  cursor_ = 0;
  construct_world();
  if (thread == kFinisher) {
    result_.outcomes.insert(program_.finish(world_.data()));
    ++result_.executions;
  } else {
    program_.threads[thread](world_.data());
  }
  state.thread[thread].status = Status::finished;
}

void Explorer::explore_all() {
  while (violation_ == nullptr) {
    if (!unfinished_.empty()) {
      Unfinished& next = unfinished_.back();
      if (next.advance != 0) {
        const auto thread = static_cast<size_t>(std::countr_zero(next.advance));
        next.advance &= next.advance - 1;
        advance(*next.state, thread);
        continue;
      }
      if (first_visit(*next.state)) {
        stack_.push_back(std::move(next.state));
      }
      unfinished_.pop_back();
    } else if (!stack_.empty()) {
      expanding_ = std::move(stack_.back());
      stack_.pop_back();
      expand(*expanding_);
    } else {
      return;
    }
  }
}

void Explorer::fail(const char* what) {
  violation_ = what;
  __builtin_longjmp(exit_.data(), 1);
}

uint64_t Explorer::perform(const Operation& operation) {
  Thread& thread = current_->thread[running_];
  if (cursor_ < thread.log.size()) {
    const Event& event = thread.log[cursor_++];
    if (event.kind != operation.kind || event.line != operation.line) {
      throw std::logic_error("weak memory model: the program is not deterministic");
    }
    return event.result;
  }
  if (thread.log.full()) {
    throw std::length_error("weak memory model: too many events in one thread");
  }
  thread.pending = operation;
  if (operation.kind == Kind::plain_read || operation.kind == Kind::plain_write) {
    ++cursor_;
    return plain_access(operation);
  }
  __builtin_longjmp(exit_.data(), 1);
}

uint64_t Explorer::plain_access(const Operation& operation) {
  const Thread& thread = current_->thread[running_];
  Cell& cell = current_->cell[operation.object];
  const auto happened = [&](size_t other, size_t index) {
    return other == running_ || thread.view.clock[other] >= index;
  };
  const bool write = operation.kind == Kind::plain_write;
  bool race = cell.writer != kInitial && !happened(thread_of(cell.writer), index_of(cell.writer));
  for (size_t t = 0; write && t < kThreads; ++t) {
    race = race || !happened(t, cell.read[t]);
  }
  const EventId id =
      append(*current_, running_, write ? operation.operand : cell.value, cell.writer);
  if (race) {
    fail("data race on non-atomic data");
  }
  if (write) {
    cell.value = operation.operand;
    cell.writer = id;
    cell.read = {};
  } else {
    cell.read[running_] = static_cast<uint8_t>(index_of(id));
  }
  return cell.value;
}

EventId Explorer::append(State& state, size_t thread, uint64_t result, EventId source) {
  Thread& t = state.thread[thread];
  if (state.trace.full()) {
    throw std::length_error("weak memory model: execution too long");
  }
  t.log.push_back({result, t.pending.file, t.pending.line, source, t.pending.kind});
  t.view.clock[thread] = static_cast<uint8_t>(t.log.size());
  const EventId id = event_id(thread, t.log.size());
  state.trace.push_back(id);
  return id;
}

void Explorer::join(const State& state, View& into, const View& from) {
  for (size_t t = 0; t < kThreads; ++t) {
    into.clock[t] = std::max(into.clock[t], from.clock[t]);
  }
  for (size_t l = 0; l < kLocations; ++l) {
    const Location& location = state.location[l];
    if (location.order.size() != 0 && into.newest[l] != from.newest[l] &&
        location.position(from.newest[l]) > location.position(into.newest[l])) {
      into.newest[l] = from.newest[l];
    }
  }
}

std::memory_order Explorer::effective_order(const Operation& operation, bool failure) {
  const std::memory_order order = failure ? operation.failure_order : operation.order;
  if (operation.kind == Kind::futex_wait) {
    return order;
  }
  if (order == std::memory_order_seq_cst || order == std::memory_order_consume) {
    throw std::invalid_argument("weak memory model: seq_cst and consume are not modelled");
  }
  const Site site{operation.file, operation.line, failure};
  result_.sites.emplace(site, order);
  if (options_.mutation != nullptr && options_.mutation->site == site) {
    return options_.mutation->order;
  }
  return order;
}

void Explorer::read_message(State& state, size_t thread, uint8_t object, size_t position,
                            std::memory_order order) {
  View& view = state.thread[thread].view;
  const Message& message = state.location[object].order[position];
  if (acquires(order) && message.carries_view) {
    join(state, view, message.view);
  }
  view.newest[object] = message.writer;
  if (message.writer == kInitial || message.release) {  // no part of load buffering (header)
    return;
  }
  const size_t writer = thread_of(message.writer);
  if (writer != thread && view.clock[writer] < index_of(message.writer)) {
    const Event& event = state.thread[writer].log[index_of(message.writer) - 1];
    auto& sites =
        event.kind == Kind::store ? result_.unsynchronized_stores : result_.unsynchronized_updates;
    sites.insert({event.file, event.line, false});
  }
}

void Explorer::write_message(State& state, size_t thread, uint8_t object, size_t position,
                             uint64_t value, EventId writer, std::memory_order order,
                             bool read_modify_write) {
  Location& location = state.location[object];
  if (location.order.full()) {
    throw std::length_error("weak memory model: too many stores to one location");
  }
  View& view = state.thread[thread].view;
  view.newest[object] = writer;
  Message message;
  message.value = value;
  message.writer = writer;
  message.release = releases(order);
  message.carries_view = message.release;
  message.view = view;
  // In place before the join below: joining compares positions in the modification order.
  location.order.insert(position, message);
  if (!read_modify_write) {
    return;
  }
  Message& source = location.order[position - 1];
  source.followed = true;
  if (!source.carries_view) {
    return;
  }
  // It continues the release sequence of the message it read.
  Message& inserted = location.order[position];
  if (inserted.release) {
    join(state, inserted.view, source.view);
  } else {
    inserted.carries_view = true;
    inserted.view = source.view;
    inserted.view.newest[object] = writer;
  }
}

template <class Apply>
void Explorer::branch(const State& state, size_t thread, Apply apply) {
  Unfinished next{std::make_unique<State>(state), 0};
  apply(*next.state);
  for (size_t t = 0; t < kThreads; ++t) {
    // `thread` made its step; a sleeper may have been woken by it.
    if (next.state->thread[t].status == Status::ready &&
        (t == thread || state.thread[t].status == Status::sleeping)) {
      next.advance |= 1U << t;
    }
  }
  unfinished_.push_back(std::move(next));
}

void Explorer::step_wake(const State& state, size_t thread) {
  const uint8_t object = state.thread[thread].pending.object;
  branch(state, thread, [&](State& next) {
    Futex& futex = next.futex[object];
    join(next, next.thread[thread].view, futex.view);
    futex.history = mix(futex.history, append(next, thread, 0, 0));
    futex.view = next.thread[thread].view;
    const uint8_t sleepers = std::exchange(futex.sleepers, uint8_t{0});
    for (size_t s = 0; s < kThreads; ++s) {
      if ((sleepers >> s & 1) != 0) {
        next.thread[s].status = Status::ready;
      }
    }
  });
}

void Explorer::step(const State& state, size_t thread) {
  const Thread& t = state.thread[thread];
  const Operation op = t.pending;
  if (op.kind == Kind::futex_wake) {
    step_wake(state, thread);
    return;
  }
  const uint8_t object = op.object;
  const Location& location = state.location[object];
  const uint64_t mask = op.bits == 64 ? ~uint64_t{0} : (uint64_t{1} << op.bits) - 1;
  const bool wait = op.kind == Kind::futex_wait;
  View known = t.view;
  if (wait) {
    join(state, known, state.futex[object].view);
  }
  const std::memory_order order = effective_order(op, false);
  const std::memory_order failure_order =
      op.kind == Kind::compare_exchange ? effective_order(op, true) : order;

  for (size_t p = location.position(known.newest[object]); p < location.order.size(); ++p) {
    const Message& message = location.order[p];
    const uint64_t old = message.value;
    if (wait) {
      branch(state, thread, [&](State& next) {
        Futex& futex = next.futex[object];
        next.thread[thread].view = known;
        futex.history = mix(futex.history, append(next, thread, 1, message.writer));
        next.thread[thread].view.newest[object] = message.writer;
        futex.view = next.thread[thread].view;
        if (old >> 32 == op.expected) {
          futex.sleepers = static_cast<uint8_t>(futex.sleepers | 1U << thread);
          next.thread[thread].status = Status::sleeping;
        }
      });
      continue;
    }
    if (op.kind == Kind::load || (op.kind == Kind::compare_exchange && old != op.expected)) {
      branch(state, thread, [&](State& next) {
        append(next, thread, old, message.writer);
        read_message(next, thread, object, p, failure_order);
      });
      continue;
    }
    if (message.followed) {  // atomicity: only the existing read-modify-write follows this message
      continue;
    }
    branch(state, thread, [&](State& next) {
      if (op.kind == Kind::store) {
        const EventId id = append(next, thread, 0, message.writer);
        write_message(next, thread, object, p + 1, op.operand, id, order, false);
        return;
      }
      uint64_t value = op.operand;
      if (op.kind == Kind::fetch_add) {
        value = (old + op.operand) & mask;
      } else if (op.kind == Kind::fetch_and) {
        value = old & op.operand;
      }
      const EventId id = append(next, thread, old, message.writer);
      read_message(next, thread, object, p, order);
      write_message(next, thread, object, p + 1, value, id, order, true);
    });
  }
}

// Everything the other threads did happens before the finisher's events.
void Explorer::start_finisher(const State& state) {
  branch(state, kFinisher, [&](State& next) {
    Thread& finisher = next.thread[kFinisher];
    finisher.status = Status::ready;
    finisher.view = next.thread[0].view;
    for (size_t t = 1; t < program_.threads.size(); ++t) {
      join(next, finisher.view, next.thread[t].view);
    }
  });
}

void Explorer::expand(const State& state) {
  if (state.thread[kFinisher].status == Status::ready) {
    step(state, kFinisher);
    return;
  }
  bool all_finished = true;
  bool progress = false;
  for (size_t t = 0; t < program_.threads.size(); ++t) {
    const Thread& thread = state.thread[t];
    all_finished = all_finished && thread.status == Status::finished;
    if (thread.status == Status::ready) {
      progress = true;
      step(state, t);
    } else if (thread.status == Status::sleeping) {
      const auto leave = [&](uint64_t result, int spurious) {
        progress = true;
        branch(state, t, [&](State& next) {
          Futex& futex = next.futex[thread.pending.object];
          futex.sleepers = static_cast<uint8_t>(futex.sleepers & ~(1U << t));
          next.thread[t].status = Status::ready;
          next.thread[t].log[next.thread[t].log.size() - 1].result = result;
          next.spurious_left -= spurious;
        });
      };
      if (thread.pending.timed) {
        leave(0, 0);
      }
      if (state.spurious_left > 0) {
        leave(1, 1);
      }
    }
  }
  if (all_finished) {
    if (state.thread[kFinisher].status == Status::not_started) {
      start_finisher(state);
    }
  } else if (!progress) {
    current_ = expanding_.get();
    violation_ = "all remaining threads sleep: lost wake-up";
  }
}

// Two interleavings with the same graph (per thread the messages read, per location the
// modification order) continue identically, so only the first one is followed.
bool Explorer::first_visit(const State& state) {
  GraphHash hash;
  for (const Thread& thread : state.thread) {
    hash.add(uint64_t{thread.log.size()} << 8 | static_cast<uint64_t>(thread.status));
    for (size_t e = 0; e < thread.log.size(); ++e) {
      hash.add(thread.log[e].result);
      hash.add(thread.log[e].source);
    }
  }
  for (size_t l = 0; l < atomics_; ++l) {
    const Location& location = state.location[l];
    hash.add(location.order.size());
    for (size_t m = 0; m < location.order.size(); ++m) {
      hash.add(location.order[m].writer);
    }
    hash.add(state.futex[l].history);
    hash.add(state.futex[l].sleepers);
  }
  hash.add(static_cast<uint64_t>(state.spurious_left));
  if (!visited_.insert(hash).second) {
    return false;
  }
  if (++result_.states > options_.max_states) {
    throw std::length_error("weak memory model: state limit reached");
  }
  return true;
}

std::string Explorer::describe_trace(const State& state) {
  static constexpr std::array<const char*, 10> kNames = {
      "plain read", "plain write",      "load",       "store",     "fetch_add", "fetch_and",
      "exchange",   "compare_exchange", "futex_wait", "futex_wake"};
  std::string text;
  for (size_t s = 0; s < state.trace.size(); ++s) {
    const size_t thread = thread_of(state.trace[s]);
    const Event& event = state.thread[thread].log[index_of(state.trace[s]) - 1];
    const std::string_view path(event.file);
    std::array<char, 160> line{};
    std::snprintf(line.data(), line.size(), "  T%zu %-16s %s:%d -> %#llx\n", thread,
                  kNames[static_cast<size_t>(event.kind)],
                  path.substr(path.find_last_of('/') + 1).data(), event.line,
                  static_cast<unsigned long long>(event.result));
    text += line.data();
  }
  return text;
}

Result Explorer::run() {
  if (program_.world_bytes > kWorldBytes || program_.threads.empty() ||
      program_.threads.size() > kFinisher) {
    throw std::length_error("weak memory model: program too large");
  }
  auto start = std::make_unique<State>();
  construct_world();
  start->spurious_left = options_.spurious_wakeups;
  for (Thread& thread : start->thread) {
    thread.view.newest.fill(kInitial);
  }
  for (size_t l = 0; l < atomics_; ++l) {
    Message initial;
    initial.value = *atomic_initial_[l];
    start->location[l].order.push_back(initial);
    start->futex[l].view.newest.fill(kInitial);
  }
  for (size_t c = 0; c < cells_; ++c) {
    start->cell[c].value = *cell_initial_[c];
  }
  uint32_t all = 0;
  for (size_t t = 0; t < program_.threads.size(); ++t) {
    start->thread[t].status = Status::ready;
    all |= 1U << t;
  }
  unfinished_.push_back({std::move(start), all});
  explore_all();
  if (violation_ != nullptr) {
    result_.failure = std::string(violation_) + "\n" + describe_trace(*current_);
  }
  return std::move(result_);
}

}  // namespace

uint8_t register_object(const uint64_t* initial, bool atomic) {
  return active->register_object(initial, atomic);
}

bool in_setup() noexcept { return active->in_setup(); }

uint64_t perform(const Operation& operation) { return active->perform(operation); }

Result explore(const ErasedProgram& program, const Options& options) {
  const auto explorer = std::make_unique<Explorer>(program, options);
  active = explorer.get();
  Result result = explorer->run();
  active = nullptr;
  return result;
}

}  // namespace detail

void require(bool condition, const char* what) {
  if (!condition) {
    detail::active->fail(what);
  }
}

}  // namespace gstack::weak
