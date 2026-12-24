#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <random>
#include <span>
#include <thread>
#include <utility>
#include <vector>

#include "common/rt/guard.h"
#include "radio/loopback/channel_hub.h"
#include "tests/radio/loopback/signals.h"

namespace gstack::radio {
namespace {

using std::chrono::milliseconds;
using Mode = SlotClock::Mode;

constexpr uint32_t kRate = 23'040'000;
constexpr uint32_t kSlot = 1000;  // not a multiple of the block size on purpose

std::shared_ptr<ChannelHub> make_hub(uint32_t endpoints, uint64_t seed = 1,
                                     Mode mode = Mode::stepped) {
  return ChannelHub::create(endpoints, kRate, seed, mode).value();
}

ChannelPort attach(const std::shared_ptr<ChannelHub>& hub, uint32_t endpoint) {
  return ChannelPort::attach(hub, endpoint).value();
}

SampleTime started(ChannelPort& port, SampleTime first) {
  const Result<SampleTime> at = port.start(first, kSlot);
  EXPECT_TRUE(at) << at.error().message;
  return at ? at.value() : -1;
}

PortStatus send(ChannelPort& port, SampleTime t, std::span<const cs16> samples) {
  const rt::RtScope scope;
  const SampleTime end = t + static_cast<SampleTime>(samples.size());
  const PortStatus status = port.reserve(t, end);
  if (status != PortStatus::ok) return status;
  port.put(t, samples);
  port.commit(end);
  return status;
}

// Without put(): the block that the slot ends in is then written for the first time when the next
// one begins, while receivers read its first part.
PortStatus send_silence(ChannelPort& port, SampleTime t, SampleTime count) {
  const rt::RtScope scope;
  const PortStatus status = port.reserve(t, t + count);
  if (status == PortStatus::ok) port.commit(t + count);
  return status;
}

PortStatus fetch(ChannelPort& port, SampleTime t, std::span<cs16> out) {
  const rt::RtScope scope;
  return port.receive(t, out);
}

// --- Determinism -----------------------------------------------------------------------------

// An endpoint whose transmission depends on everything it received up to two slots earlier: one
// wrong or misplaced sample changes all later slots of everybody.
class Talker {
 public:
  Talker(const std::shared_ptr<ChannelHub>& hub, uint32_t endpoint, SampleTime first)
      : port_(attach(hub, endpoint)), first_(first), state_{endpoint, endpoint} {
    EXPECT_EQ(started(port_, first), first);
  }

  void send_slot(int64_t slot) {  // needs receive_slot(slot - 2)
    const auto index = static_cast<size_t>(slot);
    uint64_t seed = 0;
    {
      std::unique_lock lock(mutex_);
      changed_.wait(lock, [&] { return state_.size() > index; });
      seed = state_[index];
    }
    const SampleTime begin = first_ + slot * kSlot;
    EXPECT_EQ(slot % 3 == 2 ? send_silence(port_, begin, kSlot)
                            : send(port_, begin, white_samples(kSlot, 9000, seed)),
              PortStatus::ok);
  }

  void receive_slot(int64_t slot, uint32_t piece) {
    std::vector<cs16> samples(kSlot);
    for (uint32_t at = 0; at < kSlot; at += piece) {
      const std::span<cs16> part = std::span(samples).subspan(at, std::min(piece, kSlot - at));
      EXPECT_EQ(fetch(port_, first_ + slot * kSlot + at, part), PortStatus::ok);
    }
    const std::lock_guard lock(mutex_);
    uint64_t hash = state_.back();
    for (const cs16 x : samples) {
      hash = splitmix64(hash, static_cast<uint32_t>(x.i) << 16 | static_cast<uint16_t>(x.q));
    }
    state_.push_back(hash);
    changed_.notify_all();
  }

  uint64_t result() const { return state_.back(); }

 private:
  ChannelPort port_;
  const SampleTime first_;
  std::mutex mutex_;
  std::condition_variable changed_;
  std::vector<uint64_t> state_;  // [slot]: after receive_slot(slot - 2)
};

enum class Threads { one, per_endpoint, per_direction };

std::vector<uint64_t> conversation(Threads threads, uint32_t piece, uint64_t seed) {
  constexpr uint32_t kEndpoints = 4;
  constexpr int64_t kSlots = 60;
  const std::shared_ptr<ChannelHub> hub = make_hub(kEndpoints, seed);
  for (uint32_t ue = 1; ue < kEndpoints; ++ue) {
    ChannelLink link;
    link.delay_samples = 13 * ue;
    link.gain_db = -2.0F * static_cast<float>(ue);
    link.cfo_hz = 100.0F * static_cast<float>(ue);
    link.noise_dbfs = -50;
    link.erase_probability = 0.1F;
    link.erase_samples = kSlot;
    hub->set_link(0, ue, link);
    link.cfo_hz = -link.cfo_hz;
    hub->set_link(ue, 0, link);
  }
  // Endpoint 0 is 300 samples early, as a gNB receives before its slot begins. Slot s of the others
  // therefore needs its slot s + 1, and they stop one slot earlier.
  std::vector<std::unique_ptr<Talker>> talkers;
  for (uint32_t e = 0; e < kEndpoints; ++e) {
    talkers.push_back(std::make_unique<Talker>(hub, e, e == 0 ? -300 : 0));
  }
  const auto slots_to_receive = [](uint32_t e) { return e == 0 ? kSlots : kSlots - 1; };

  const auto send_all = [&](uint32_t e) {
    std::mt19937 random(e);
    for (int64_t slot = 0; slot < kSlots; ++slot) {
      talkers[e]->send_slot(slot);
      if (random() % 8 == 0) std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
  };
  const auto receive_all = [&](uint32_t e) {
    std::mt19937 random(e + 100);
    for (int64_t slot = 0; slot < slots_to_receive(e); ++slot) {
      talkers[e]->receive_slot(slot, piece);
      if (random() % 8 == 0) std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
  };
  const auto take_turns = [&](uint32_t e) {
    for (int64_t slot = 0; slot < kSlots; ++slot) {
      if (slot == 0) talkers[e]->send_slot(0);
      if (slot + 1 < kSlots) talkers[e]->send_slot(slot + 1);
      if (slot < slots_to_receive(e)) talkers[e]->receive_slot(slot, piece);
    }
  };

  std::vector<std::thread> workers;
  if (threads == Threads::one) {
    for (int64_t slot = 0; slot < kSlots; ++slot) {
      for (auto& talker : talkers) talker->send_slot(slot);
      talkers[0]->receive_slot(slot, piece);
      for (uint32_t e = 1; e < kEndpoints && slot > 0; ++e) {
        talkers[e]->receive_slot(slot - 1, piece);
      }
    }
  }
  for (uint32_t e = 0; e < kEndpoints && threads != Threads::one; ++e) {
    if (threads == Threads::per_endpoint) {
      workers.emplace_back(take_turns, e);
    } else {
      workers.emplace_back(send_all, e);
      workers.emplace_back(receive_all, e);
    }
  }
  for (std::thread& worker : workers) worker.join();

  std::vector<uint64_t> results;
  results.reserve(talkers.size());
  for (const auto& talker : talkers) results.push_back(talker->result());
  return results;
}

TEST(SteppedHub, ResultDependsNeitherOnThreadsNorOnPacketSize) {
  const std::vector<uint64_t> expected = conversation(Threads::one, kSlot, 5);
  EXPECT_EQ(conversation(Threads::one, 64, 5), expected);
  EXPECT_EQ(conversation(Threads::one, 77, 5), expected);
  EXPECT_EQ(conversation(Threads::per_endpoint, kSlot, 5), expected);
  EXPECT_EQ(conversation(Threads::per_endpoint, 250, 5), expected);
  for (int repeat = 0; repeat < 3; ++repeat) {
    EXPECT_EQ(conversation(Threads::per_direction, 125, 5), expected);
  }
  EXPECT_NE(conversation(Threads::one, kSlot, 6), expected);
}

// --- Who waits for whom ----------------------------------------------------------------------

// A call in a thread of its own. The tests only claim that it has not returned while it must not:
// a slow machine cannot break that.
class Pending {
 public:
  template <class Function>
  explicit Pending(Function function)
      : thread_([this, function] {
          status_ = function();
          done_ = true;
        }) {}
  ~Pending() {
    if (thread_.joinable()) thread_.join();
  }
  Pending(const Pending&) = delete;
  Pending& operator=(const Pending&) = delete;

  bool still_waits() const {
    std::this_thread::sleep_for(milliseconds(30));
    return !done_;
  }
  PortStatus result() {
    thread_.join();
    return status_;
  }

 private:
  std::atomic<bool> done_{false};
  PortStatus status_ = PortStatus::ok;
  std::thread thread_;
};

TEST(SteppedHub, NothingMovesBeforeEveryEndpointHasStarted) {
  const std::shared_ptr<ChannelHub> hub = make_hub(3);
  hub->set_link(1, 0, {});
  ChannelPort a = attach(hub, 0), b = attach(hub, 1);
  started(a, 0);
  started(b, 0);
  const std::vector<cs16> x = white_samples(kSlot, 1000, 1);
  EXPECT_EQ(send(a, 0, x), PortStatus::ok);
  EXPECT_EQ(send(b, 0, x), PortStatus::ok);
  std::vector<cs16> out(kSlot);
  Pending receive([&] { return fetch(a, 0, out); });
  EXPECT_TRUE(receive.still_waits());  // endpoint 2 does not exist yet
  ChannelPort c = attach(hub, 2);
  EXPECT_TRUE(receive.still_waits());
  started(c, 0);
  EXPECT_TRUE(receive.still_waits());  // started, but nothing sent
  EXPECT_EQ(send(c, 0, x), PortStatus::ok);
  EXPECT_EQ(receive.result(), PortStatus::ok);
  EXPECT_EQ(out, x);
}

TEST(SteppedHub, WaitsForExactlyTheSamplesItNeeds) {
  const std::shared_ptr<ChannelHub> hub = make_hub(2);
  ChannelLink link;
  link.delay_samples = 100;
  hub->set_link(1, 0, link);
  ChannelPort a = attach(hub, 0), b = attach(hub, 1);
  started(a, 0);
  started(b, 0);
  std::vector<cs16> out(500);
  const std::vector<cs16> x = white_samples(500, 1000, 1);
  EXPECT_EQ(send(a, 0, x), PortStatus::ok);
  EXPECT_EQ(send(b, 0, std::span(x).first(399)), PortStatus::ok);
  Pending receive([&] { return fetch(a, 0, out); });
  EXPECT_TRUE(receive.still_waits());
  EXPECT_EQ(send(b, 399, std::span(x).subspan(399, 1)), PortStatus::ok);  // 400 + 100 = 500
  EXPECT_EQ(receive.result(), PortStatus::ok);
  EXPECT_TRUE(std::equal(x.begin(), x.begin() + 400, out.begin() + 100));

  // The own transmitter counts too, although no link leads back.
  Pending ahead([&] { return fetch(a, 500, out); });
  EXPECT_EQ(send(b, 400, std::vector<cs16>(1000)), PortStatus::ok);
  EXPECT_TRUE(ahead.still_waits());
  EXPECT_EQ(send(a, 500, std::vector<cs16>(500)), PortStatus::ok);
  EXPECT_EQ(ahead.result(), PortStatus::ok);
}

TEST(SteppedHub, StoppedEndpointIsSilentAndTheOthersGoOn) {
  for (const bool destroy : {false, true}) {
    const std::shared_ptr<ChannelHub> hub = make_hub(2);
    hub->set_link(1, 0, {});
    hub->set_link(0, 1, {});
    ChannelPort a = attach(hub, 0);
    auto b = std::make_unique<ChannelPort>(attach(hub, 1));
    started(a, 0);
    started(*b, 0);
    const std::vector<cs16> x = white_samples(700, 1000, 2);
    EXPECT_EQ(send(*b, 0, x), PortStatus::ok);
    EXPECT_EQ(send(a, 0, std::vector<cs16>(5000)), PortStatus::ok);
    std::vector<cs16> out(1000);
    Pending receive([&] { return fetch(a, 0, out); });
    EXPECT_TRUE(receive.still_waits());
    if (destroy) {
      b.reset();
    } else {
      b->stop();
    }
    EXPECT_EQ(receive.result(), PortStatus::ok);
    EXPECT_TRUE(std::equal(x.begin(), x.end(), out.begin()));  // all that was sent arrives
    EXPECT_TRUE(std::all_of(out.begin() + 700, out.end(), [](cs16 s) { return s == cs16{}; }));
    EXPECT_EQ(fetch(a, 1000, out), PortStatus::ok);
    // It does not receive any more either: a sender may run over the ring.
    const std::vector<cs16> silence(ChannelPort::kMaxSamples);
    for (SampleTime t = 5000; t < 2 * SampleTime{SampleRing::kSamples};
         t += ChannelPort::kMaxSamples) {
      ASSERT_EQ(send(a, t, silence), PortStatus::ok);
    }
    if (!destroy) {
      const Result<SampleTime> again = b->start(5000, kSlot);
      ASSERT_FALSE(again);
      EXPECT_EQ(again.error().code, Errc::invalid_state);
    }
  }
}

TEST(SteppedHub, OthersWaitForAnExpectedRestart) {
  const std::shared_ptr<ChannelHub> hub = make_hub(2);
  hub->set_link(1, 0, {});
  hub->set_link(0, 1, {});
  hub->expect_restart(1);
  ChannelPort a = attach(hub, 0);
  auto b = std::make_unique<ChannelPort>(attach(hub, 1));
  started(a, 0);
  started(*b, 0);
  const std::vector<cs16> x = white_samples(3000, 1000, 3);
  EXPECT_EQ(send(a, 0, x), PortStatus::ok);
  EXPECT_EQ(send(*b, 0, std::span(x).first(1000)), PortStatus::ok);
  std::vector<cs16> out(1000);
  EXPECT_EQ(fetch(*b, 0, out), PortStatus::ok);
  EXPECT_EQ(fetch(a, 0, out), PortStatus::ok);
  b->stop();
  Pending receive([&] { return fetch(a, 1000, out); });
  EXPECT_TRUE(receive.still_waits());
  // It cannot go back to samples it received already: the next slot boundary is taken.
  EXPECT_EQ(started(*b, 200), 1200);
  EXPECT_EQ(send(*b, 1200, std::span(x).subspan(1200, 1000)), PortStatus::ok);
  EXPECT_EQ(receive.result(), PortStatus::ok);
  EXPECT_TRUE(std::all_of(out.begin(), out.begin() + 200, [](cs16 s) { return s == cs16{}; }));
  EXPECT_TRUE(std::equal(out.begin() + 200, out.end(), x.begin() + 1200));
  // What the other one sent in the meantime is still there.
  EXPECT_EQ(fetch(*b, 1200, out), PortStatus::ok);
  EXPECT_TRUE(std::equal(out.begin(), out.end(), x.begin() + 1200));

  b->stop();
  Pending last([&] { return fetch(a, 2000, out); });
  EXPECT_TRUE(last.still_waits());
  b.reset();  // gone for good
  EXPECT_EQ(last.result(), PortStatus::ok);
}

TEST(SteppedHub, SilenceIsFinalUpToTheBlockThatIsWrittenNext) {
  const std::shared_ptr<ChannelHub> hub = make_hub(2);
  hub->set_link(0, 1, {});
  ChannelPort a = attach(hub, 0), b = attach(hub, 1);
  started(a, 0);
  started(b, 0);
  EXPECT_EQ(send_silence(b, 0, 1000), PortStatus::ok);
  const std::vector<cs16> x = white_samples(100, 1000, 9);
  ASSERT_EQ(a.reserve(100, 200), PortStatus::ok);
  std::vector<cs16> out(64), rest(36);
  EXPECT_EQ(fetch(b, 0, out), PortStatus::ok);  // [0, 64) is silent whatever comes
  Pending receive([&] { return fetch(b, 64, rest); });
  EXPECT_TRUE(receive.still_waits());  // but the sender may open the block of sample 100 now
  a.put(100, x);
  a.commit(200);
  EXPECT_EQ(receive.result(), PortStatus::ok);
  EXPECT_EQ(rest, std::vector<cs16>(36));
  EXPECT_EQ(fetch(b, 100, rest), PortStatus::ok);
  EXPECT_TRUE(std::equal(rest.begin(), rest.end(), x.begin()));
}

TEST(SteppedHub, StartLeavesItsFirstBlockToTheSender) {
  const std::shared_ptr<ChannelHub> hub = make_hub(2);
  hub->set_link(0, 1, {});
  ChannelPort a = attach(hub, 0), b = attach(hub, 1);
  started(a, -300);  // inside of the block [-320, -256)
  started(b, -400);
  EXPECT_EQ(send_silence(b, -400, 1000), PortStatus::ok);
  std::vector<cs16> out(80), rest(20);
  EXPECT_EQ(fetch(b, -400, out), PortStatus::ok);
  Pending receive([&] { return fetch(b, -320, rest); });
  EXPECT_TRUE(receive.still_waits());
  EXPECT_EQ(send(a, -300, white_samples(100, 1000, 10)), PortStatus::ok);
  EXPECT_EQ(receive.result(), PortStatus::ok);
  EXPECT_EQ(rest, std::vector<cs16>(20));
}

TEST(SteppedHub, StopWaitsForTheCallThatIsRunning) {
  const std::shared_ptr<ChannelHub> hub = make_hub(2);
  hub->set_link(0, 1, {});
  ChannelPort a = attach(hub, 0), b = attach(hub, 1);
  started(a, 0);
  started(b, 0);
  const std::vector<cs16> x = white_samples(100, 1000, 11);
  ASSERT_EQ(a.reserve(0, 100), PortStatus::ok);  // the call lasts until commit()
  Pending stop([&] {
    a.stop();
    return PortStatus::ok;
  });
  EXPECT_TRUE(stop.still_waits());
  a.put(0, x);
  a.commit(100);
  EXPECT_EQ(stop.result(), PortStatus::ok);
  // The piece was not cut, and the other endpoint does not wait any more.
  EXPECT_EQ(send_silence(b, 0, 200), PortStatus::ok);
  std::vector<cs16> out(200);
  EXPECT_EQ(fetch(b, 0, out), PortStatus::ok);
  EXPECT_TRUE(std::equal(x.begin(), x.end(), out.begin()));
}

TEST(SteppedHub, StopEndsTheOwnCalls) {
  const std::shared_ptr<ChannelHub> hub = make_hub(2);
  hub->set_link(0, 1, {});
  ChannelPort a = attach(hub, 0), b = attach(hub, 1);
  started(a, 0);
  started(b, 0);
  std::vector<cs16> out(1000);
  Pending receive([&] { return fetch(a, 0, out); });
  // The ring is full once the other endpoint is a whole turn behind.
  Pending transmit([&] {
    const std::vector<cs16> x(ChannelPort::kMaxSamples / 2);
    PortStatus status = PortStatus::ok;
    for (SampleTime t = 0; status == PortStatus::ok; t += static_cast<SampleTime>(x.size())) {
      status = send(a, t, x);
    }
    return status;
  });
  EXPECT_TRUE(transmit.still_waits());
  a.stop();
  EXPECT_EQ(receive.result(), PortStatus::stopped);
  EXPECT_EQ(transmit.result(), PortStatus::stopped);
  EXPECT_EQ(fetch(a, 0, out), PortStatus::stopped);
  EXPECT_EQ(a.reserve(1 << 20, (1 << 20) + 1), PortStatus::stopped);
}

TEST(SteppedHub, FastSenderWaitsForASlowReceiver) {
  // Several turns of the ring, with the largest delay: nothing is overwritten too early.
  const std::shared_ptr<ChannelHub> hub = make_hub(2);
  ChannelLink link;
  link.delay_samples = kMaxLinkDelay;
  hub->set_link(0, 1, link);
  ChannelPort a = attach(hub, 0), b = attach(hub, 1);
  started(a, 0);
  started(b, 0);
  constexpr SampleTime kTotal = 3 * SampleTime{SampleRing::kSamples};
  constexpr int64_t kPiece = 30'000;
  const auto value = [](SampleTime t) {
    return cs16{static_cast<int16_t>(t % 30'011), static_cast<int16_t>(t / 1000 % 30'000)};
  };
  std::thread sender([&] {
    std::vector<cs16> x(kPiece);
    for (SampleTime t = 0; t < kTotal; t += kPiece) {
      for (int64_t k = 0; k < kPiece; ++k) x[static_cast<size_t>(k)] = value(t + k);
      ASSERT_EQ(send(a, t, x), PortStatus::ok);
    }
  });
  std::vector<cs16> out(5000);
  for (SampleTime t = 0; t < kTotal; t += 5000) {
    ASSERT_EQ(send(b, t, std::vector<cs16>(5000)), PortStatus::ok);
    ASSERT_EQ(fetch(b, t, out), PortStatus::ok);
    for (int64_t k = 0; k < 5000; ++k) {
      const SampleTime at = t + k - kMaxLinkDelay;
      ASSERT_EQ(out[static_cast<size_t>(k)], at < 0 ? cs16{} : value(at)) << t + k;
    }
  }
  sender.join();
}

TEST(SteppedHub, ReceiverStaysOutOfBlocksThatAreNotSentYet) {
  // The sender ends at block boundaries, and the receiver asks for a few samples before them: the
  // rest of its last block is just being written. TSan sees it if the receiver looks there.
  const std::shared_ptr<ChannelHub> hub = make_hub(2);
  ChannelLink link;
  link.delay_samples = 13;
  hub->set_link(0, 1, link);
  ChannelPort a = attach(hub, 0), b = attach(hub, 1);
  started(a, 0);
  started(b, 0);
  constexpr SampleTime kTotal = 200'000;
  const std::vector<cs16> x = white_samples(kTotal, 1000, 6);
  std::thread sender([&] {
    for (SampleTime t = 0; t < kTotal; t += kBlockSamples) {
      const std::span<const cs16> block =
          std::span(x).subspan(static_cast<size_t>(t), kBlockSamples);
      ASSERT_EQ(send(a, t, block), PortStatus::ok);
    }
  });
  EXPECT_EQ(send_silence(b, 0, 100'000), PortStatus::ok);
  EXPECT_EQ(send_silence(b, 100'000, 100'000), PortStatus::ok);
  std::vector<cs16> out(35);
  for (SampleTime t = 0; t + 35 <= kTotal; t += 35) {
    ASSERT_EQ(fetch(b, t, out), PortStatus::ok);
    for (SampleTime k = 0; k < 35; ++k) {
      const cs16 expected = t + k < 13 ? cs16{} : x[static_cast<size_t>(t + k - 13)];
      ASSERT_EQ(out[static_cast<size_t>(k)], expected) << t + k;
    }
  }
  sender.join();
}

TEST(SteppedHub, LongPauseOfASenderIsSilence) {
  // Longer than the ring: the receiver must be able to pass the pause while the sender is in it.
  const std::shared_ptr<ChannelHub> hub = make_hub(2);
  hub->set_link(0, 1, {});
  ChannelPort a = attach(hub, 0), b = attach(hub, 1);
  started(a, 0);
  started(b, 0);
  constexpr SampleTime kResume = 2 * SampleTime{SampleRing::kSamples} + 777;
  const std::vector<cs16> x = white_samples(1000, 1000, 4);
  Pending sender([&] {
    const PortStatus status = send(a, 0, x);
    return status == PortStatus::ok ? send(a, kResume, x) : status;
  });
  std::vector<cs16> out(1000);
  for (SampleTime t = 0; t < kResume + 1000; t += 1000) {
    ASSERT_EQ(send(b, t, out), PortStatus::ok);
    if (t + 1000 > kResume + 1000) break;
    ASSERT_EQ(fetch(b, t, out), PortStatus::ok);
    for (int64_t k = 0; k < 1000; ++k) {
      const SampleTime at = t + k;
      const cs16 expected = at < 1000       ? x[static_cast<size_t>(at)]
                            : at >= kResume ? x[static_cast<size_t>(at - kResume)]
                                            : cs16{};
      ASSERT_EQ(out[static_cast<size_t>(k)], expected) << at;
    }
  }
  EXPECT_EQ(sender.result(), PortStatus::ok);
}

TEST(SteppedHub, ThirtyThreeEndpointsDoNotLockUp) {
  constexpr uint32_t kEndpoints = 33;
  constexpr int64_t kSlots = 100;
  const std::shared_ptr<ChannelHub> hub = make_hub(kEndpoints);
  for (uint32_t ue = 1; ue < kEndpoints; ++ue) {
    hub->set_link(0, ue, {});
    hub->set_link(ue, 0, {});
  }
  std::vector<std::thread> threads;
  std::atomic<uint32_t> failures{0};
  for (uint32_t e = 0; e < kEndpoints; ++e) {
    threads.emplace_back([&, e] {
      ChannelPort port = attach(hub, e);
      started(port, 0);
      std::vector<cs16> out(kSlot);
      // UE e sends in slots e - 1, e + 31, ... only; the gNB sends the slot number.
      for (int64_t slot = 0; slot < kSlots; ++slot) {
        const bool sends = e == 0 || slot % 32 == e - 1;
        const auto level = static_cast<int16_t>(e == 0 ? slot + 1 : e);
        const std::vector<cs16> x(kSlot, cs16{level, 0});
        const PortStatus sent =
            sends ? send(port, slot * kSlot, x) : send_silence(port, slot * kSlot, kSlot);
        if (sent != PortStatus::ok) ++failures;
        if (fetch(port, slot * kSlot, out) != PortStatus::ok) ++failures;
        const auto expected = static_cast<int16_t>(e == 0 ? slot % 32 + 1 : slot + 1);
        if (out[0] != cs16{expected, 0} || out[kSlot - 1] != cs16{expected, 0}) ++failures;
      }
    });
  }
  for (std::thread& thread : threads) thread.join();
  EXPECT_EQ(failures, 0U);
}

// --- Ordering ----------------------------------------------------------------------------------

// Two threads that take turns with a relaxed counter: it forces the order in which they run and
// tells TSan nothing. Each test puts one access of the sender right beside one of the receiver; if
// the hub does not order the two, TSan reports a race in every run.
class Turns {
 public:
  void advance() { turn_.fetch_add(1, std::memory_order_relaxed); }
  void wait_for(int turn) const {
    while (turn_.load(std::memory_order_relaxed) < turn) std::this_thread::yield();
  }

 private:
  std::atomic<int> turn_{0};
};

TEST(HubOrdering, BlockIsOpenedBeforeItsFirstPartIsFinal) {
  const std::shared_ptr<ChannelHub> hub = make_hub(2);
  hub->set_link(0, 1, {});
  ChannelPort a = attach(hub, 0), b = attach(hub, 1);
  started(a, 0);
  started(b, 0);
  EXPECT_EQ(send_silence(b, 0, 100), PortStatus::ok);
  const std::vector<cs16> x(10, cs16{5, 6});
  Turns turns;
  std::thread sender([&] {
    EXPECT_EQ(send_silence(a, 0, 10), PortStatus::ok);
    ASSERT_EQ(a.reserve(10, 20), PortStatus::ok);
    a.put(10, x);  // the same block
    turns.advance();
    turns.wait_for(2);
    a.commit(20);
  });
  turns.wait_for(1);
  std::vector<cs16> out(10, cs16{1, 1});
  EXPECT_EQ(fetch(b, 0, out), PortStatus::ok);
  EXPECT_EQ(out, std::vector<cs16>(10));
  turns.advance();
  sender.join();
}

TEST(HubOrdering, ReceiverStaysOutOfTheBlockBehindTheFinalSamples) {
  const std::shared_ptr<ChannelHub> hub = make_hub(2);
  ChannelLink link;
  link.delay_samples = 13;
  hub->set_link(0, 1, link);
  ChannelPort a = attach(hub, 0), b = attach(hub, 1);
  started(a, 0);
  started(b, 0);
  EXPECT_EQ(send_silence(b, 0, 100), PortStatus::ok);
  const std::vector<cs16> x(kBlockSamples, cs16{5, 6});
  Turns turns;
  std::thread sender([&] {
    EXPECT_EQ(send(a, 0, x), PortStatus::ok);
    ASSERT_EQ(a.reserve(64, 128), PortStatus::ok);
    a.put(64, x);
    turns.advance();
    turns.wait_for(2);
    a.commit(128);
  });
  turns.wait_for(1);
  std::vector<cs16> out(13);  // [64, 77) needs exactly the samples before 64
  EXPECT_EQ(fetch(b, 64, out), PortStatus::ok);
  EXPECT_EQ(out, std::vector<cs16>(13, cs16{5, 6}));
  turns.advance();
  sender.join();
}

TEST(HubOrdering, SamplesAreReadBeforeTheyAreOverwritten) {
  const std::shared_ptr<ChannelHub> hub = make_hub(2, 1, Mode::realtime);
  hub->set_link(0, 1, {});
  ChannelPort a = attach(hub, 0), b = attach(hub, 1);
  started(a, 0);
  started(b, 0);
  const std::vector<cs16> x(100'000, cs16{5, 6});
  constexpr SampleTime kSent = 500'000;
  for (SampleTime t = 0; t < kSent; t += 100'000) ASSERT_EQ(send(a, t, x), PortStatus::ok);
  // The ring keeps 2^19 = 524 288 samples; the next piece replaces everything before 75 776.
  constexpr SampleTime kOldest = 69'760;
  Turns turns;
  std::thread receiver([&] {
    turns.wait_for(1);
    std::vector<cs16> out(kBlockSamples);
    EXPECT_EQ(fetch(b, kOldest, out), PortStatus::ok);
    EXPECT_EQ(out, std::vector<cs16>(kBlockSamples, cs16{5, 6}));
    turns.advance();
  });
  turns.advance();
  turns.wait_for(2);
  EXPECT_EQ(send(a, kSent, x), PortStatus::ok);
  receiver.join();
}

// --- Set-up ----------------------------------------------------------------------------------

TEST(Hub, RandomNumbersDifferBetweenEndpoints) {
  // The same sender and the same settings: only the receiver differs.
  const auto received = [](const ChannelLink& link) {
    const std::shared_ptr<ChannelHub> hub = make_hub(3);
    hub->set_link(0, 1, link);
    hub->set_link(0, 2, link);
    std::vector<ChannelPort> ports;
    const std::vector<cs16> ones(10'000, cs16{1000, 1000});
    for (uint32_t e = 0; e < 3; ++e) {
      ports.push_back(attach(hub, e));
      started(ports.back(), 0);
      EXPECT_EQ(send(ports.back(), 0, ones), PortStatus::ok);
    }
    std::vector<std::vector<cs16>> out(2, ones);
    for (size_t r = 0; r < 2; ++r) EXPECT_EQ(fetch(ports[r + 1], 0, out[r]), PortStatus::ok);
    return out;
  };
  ChannelLink link;
  link.erase_probability = 0.5F;
  link.erase_samples = 10;
  std::vector<std::vector<cs16>> out = received(link);
  size_t both = 0;
  for (size_t k = 0; k < 10'000; k += 10) {
    if (out[0][k] == cs16{} && out[1][k] == cs16{}) ++both;
  }
  EXPECT_NEAR(static_cast<double>(both) / 1000, 0.25, 4 * std::sqrt(0.25 * 0.75 / 1000));

  link = {};
  link.gain_db = -std::numeric_limits<float>::infinity();
  link.noise_dbfs = -20;
  out = received(link);
  const double limit = 5 * std::sqrt(energy(out[0]) * energy(out[1]) / 10'000);
  EXPECT_GT(energy(out[0]), 1e10);
  EXPECT_LT(std::abs(correlate(out[0], out[1])), limit);
}

TEST(Hub, ReportsBadSetups) {
  EXPECT_FALSE(ChannelHub::create(0, kRate, 1));
  EXPECT_FALSE(ChannelHub::create(65, kRate, 1));
  EXPECT_FALSE(ChannelHub::create(2, 0, 1));
  EXPECT_FALSE(ChannelPort::attach(nullptr, 0));

  const std::shared_ptr<ChannelHub> hub = make_hub(2);
  EXPECT_FALSE(ChannelPort::attach(hub, 2));
  {
    const ChannelPort first = attach(hub, 1);
    EXPECT_FALSE(ChannelPort::attach(hub, 1));
  }
  EXPECT_TRUE(ChannelPort::attach(hub, 1));  // free again

  ChannelLink link;
  link.gain_db = 100;
  hub->set_link(0, 1, link);
  const Result<ChannelPort> port = ChannelPort::attach(hub, 0);
  ASSERT_FALSE(port);
  EXPECT_EQ(port.error().message, "channel link 0 -> 1: gain_db is above 30");
}

TEST(Hub, LimitsTheSumOfAllLinks) {
  std::shared_ptr<ChannelHub> hub = make_hub(3);
  ChannelLink link;
  link.gain_db = 24;  // 15.8; twice that is just below 32
  hub->set_link(0, 2, link);
  hub->set_link(1, 2, link);
  hub->set_link(1, 2, link);  // replaces the one before
  EXPECT_TRUE(ChannelPort::attach(hub, 0));
  link.gain_db = 25;
  hub->set_link(1, 2, link);
  EXPECT_FALSE(ChannelPort::attach(hub, 0));

  hub = make_hub(3);
  link.gain_db = 0;
  link.noise_dbfs = 8;
  hub->set_link(0, 2, link);
  EXPECT_TRUE(ChannelPort::attach(hub, 0));
  hub->set_link(1, 2, link);  // 8 dBFS twice is 11 dBFS
  EXPECT_FALSE(ChannelPort::attach(hub, 0));
}

TEST(Hub, RejectsFadingWithoutItsModule) {
#if !GSTACK_RADIO_FADING
  const std::shared_ptr<ChannelHub> hub = make_hub(2);
  ChannelLink link;
  link.tdl_profile = 1;
  hub->set_link(0, 1, link);
  EXPECT_FALSE(ChannelPort::attach(hub, 0));
#endif
}

TEST(Hub, NoiseOfAllLinksAddsUp) {
  const std::shared_ptr<ChannelHub> hub = make_hub(3);
  ChannelLink link;
  link.noise_dbfs = -43;  // twice: -40
  hub->set_link(0, 2, link);
  hub->set_link(1, 2, link);
  std::vector<ChannelPort> ports;
  for (uint32_t e = 0; e < 3; ++e) {
    ports.push_back(attach(hub, e));
    started(ports.back(), 0);
  }
  std::vector<cs16> out(100'000);
  for (ChannelPort& port : ports) EXPECT_EQ(send(port, 0, out), PortStatus::ok);
  EXPECT_EQ(fetch(ports[2], 0, out), PortStatus::ok);
  EXPECT_NEAR(10 * std::log10(energy(out) / 1e5 / 32'768 / 32'768), -39.99, 0.06);
  EXPECT_EQ(fetch(ports[0], 0, out), PortStatus::ok);  // nothing leads to endpoint 0
  EXPECT_EQ(energy(out), 0);
}

// --- Realtime mode ---------------------------------------------------------------------------

TEST(RealtimeHub, NobodyWaitsAndLateSamplesAreSilence) {
  const std::shared_ptr<ChannelHub> hub = make_hub(3, 1, Mode::realtime);
  hub->set_link(0, 1, {});
  hub->set_link(2, 1, {});  // endpoint 2 never shows up
  ChannelPort a = attach(hub, 0), b = attach(hub, 1);
  EXPECT_EQ(started(a, 0), 0);
  started(b, 1'000'000);
  const std::vector<cs16> x = white_samples(1000, 1000, 5);
  std::vector<cs16> out(1000);
  EXPECT_EQ(send(a, 0, std::span(x).first(600)), PortStatus::ok);
  EXPECT_EQ(fetch(b, 0, out), PortStatus::ok);
  EXPECT_TRUE(std::equal(x.begin(), x.begin() + 600, out.begin()));
  EXPECT_TRUE(std::all_of(out.begin() + 600, out.end(), [](cs16 s) { return s == cs16{}; }));
}

TEST(RealtimeHub, StreamBeginsInTheFuture) {
  const std::shared_ptr<ChannelHub> hub = make_hub(2, 1, Mode::realtime);
  ChannelPort a = attach(hub, 0), b = attach(hub, 1);
  const int64_t before = monotonic_ns();
  EXPECT_EQ(started(a, -300), -300);
  EXPECT_GE(a.mono_at(-300), before + 1'000'000);
  EXPECT_LE(a.mono_at(-300), monotonic_ns() + 1'000'000);
  EXPECT_TRUE(a.sleep_until(a.mono_at(100'000)));
  EXPECT_GE(monotonic_ns(), a.mono_at(100'000));
  // On the running axis a start in the past is moved to a slot boundary at least 1 ms ahead.
  const int64_t now = monotonic_ns();
  const SampleTime at = started(b, -300);
  EXPECT_EQ((at + 300) % kSlot, 0);
  EXPECT_GE(b.mono_at(at), now + 1'000'000);
  EXPECT_LT(b.mono_at(at - kSlot), monotonic_ns() + 1'000'000);
  b.stop();
  EXPECT_FALSE(b.sleep_until(monotonic_ns() + 1'000'000'000'000));
}

TEST(RealtimeHub, ReceiverThatIsTooLateNoticesIt) {
  const std::shared_ptr<ChannelHub> hub = make_hub(2, 1, Mode::realtime);
  hub->set_link(0, 1, {});
  ChannelPort a = attach(hub, 0), b = attach(hub, 1);
  started(a, 0);
  started(b, 0);
  const std::vector<cs16> x(50'000, cs16{1, 1});
  for (SampleTime t = 0; t < 1'000'000; t += 50'000) EXPECT_EQ(send(a, t, x), PortStatus::ok);
  std::vector<cs16> out(1000, cs16{5, 5});
  EXPECT_EQ(fetch(b, 100'000, out), PortStatus::overrun);
  EXPECT_EQ(out[0], (cs16{5, 5}));
  EXPECT_EQ(fetch(b, 900'000, out), PortStatus::ok);
  EXPECT_EQ(out[0], (cs16{1, 1}));
}

// How far back a receiver may read is 2^19 samples of the ring, less the 64 of the block that the
// sender may still finish and the 69 696 of history a read may need (delay, taps, rest of a block).
TEST(RealtimeHub, ReceiverMayBeExactlyTheRingBehind) {
  const std::shared_ptr<ChannelHub> hub = make_hub(2, 1, Mode::realtime);
  hub->set_link(0, 1, {});
  ChannelPort a = attach(hub, 0), b = attach(hub, 1);
  started(a, 0);
  started(b, 0);
  const std::vector<cs16> x(100'000, cs16{1, 1});
  constexpr SampleTime kEnd = 1'000'000;
  for (SampleTime t = 0; t < kEnd; t += 100'000) ASSERT_EQ(send(a, t, x), PortStatus::ok);
  constexpr SampleTime kOldest = kEnd + 64 - (524'288 - 69'696);
  static_assert(kOldest == kEnd - ChannelHub::kMaxLead);
  std::vector<cs16> out(100);
  EXPECT_EQ(fetch(b, kOldest - 1, out), PortStatus::overrun);
  EXPECT_EQ(fetch(b, kOldest, out), PortStatus::ok);
  EXPECT_EQ(out, std::vector<cs16>(100, cs16{1, 1}));
}

// The sender runs over the ring while receivers read as far back as they may and further. Every
// result is either right or an overrun; TSan checks that the two never touch the same samples. The
// counters are relaxed, so that they do not order the threads in place of the hub.
TEST(RealtimeHub, SenderAndLateReceiversNeverCollide) {
  constexpr uint32_t kReceivers = 3;
  const std::shared_ptr<ChannelHub> hub = make_hub(kReceivers + 1, 1, Mode::realtime);
  for (uint32_t r = 1; r <= kReceivers; ++r) hub->set_link(0, r, {});
  ChannelPort sender = attach(hub, 0);
  started(sender, 0);
  std::atomic<SampleTime> sent{0};
  std::atomic<bool> done{false};
  constexpr auto kRelaxed = std::memory_order_relaxed;
  std::atomic<uint32_t> wrong{0}, good{0}, overrun{0};
  const auto value = [](SampleTime t) {
    return cs16{static_cast<int16_t>(t / 64 % 32'749), static_cast<int16_t>(t % 101)};
  };
  std::vector<std::thread> threads;
  for (uint32_t r = 1; r <= kReceivers; ++r) {
    threads.emplace_back([&, r] {
      ChannelPort port = attach(hub, r);
      started(port, 0);
      std::mt19937_64 random(r);
      std::vector<cs16> out(700);
      while (!done.load(kRelaxed)) {
        const SampleTime last = sent.load(kRelaxed);
        const auto back = static_cast<SampleTime>(random() % SampleRing::kSamples);
        const SampleTime t = std::max<SampleTime>(0, last - 700 - back);
        if (last < 700) continue;
        const PortStatus status = fetch(port, t, out);
        if (status == PortStatus::overrun) {
          overrun.fetch_add(1, kRelaxed);
          continue;
        }
        good.fetch_add(1, kRelaxed);
        for (size_t k = 0; k < out.size(); ++k) {
          if (out[k] != value(t + static_cast<SampleTime>(k))) wrong.fetch_add(1, kRelaxed);
        }
      }
    });
  }
  std::vector<cs16> x(5000);
  uint32_t dropped = 0;
  SampleTime t = 0;
  // As long as it takes to see both outcomes, but at least ten turns of the ring.
  while (t < 10 * SampleTime{SampleRing::kSamples} || good.load(kRelaxed) < 100 ||
         overrun.load(kRelaxed) < 100) {
    for (size_t k = 0; k < x.size(); ++k) x[k] = value(t + static_cast<SampleTime>(k));
    PortStatus status = send(sender, t, x);
    while (status == PortStatus::overrun) {  // a receiver is in the way
      ++dropped;
      status = send(sender, t, x);
    }
    ASSERT_EQ(status, PortStatus::ok);
    t += static_cast<SampleTime>(x.size());
    sent.store(t, kRelaxed);
  }
  done = true;
  for (std::thread& thread : threads) thread.join();
  EXPECT_EQ(wrong, 0U);
  RecordProperty("dropped", static_cast<int>(dropped));
}

}  // namespace
}  // namespace gstack::radio
