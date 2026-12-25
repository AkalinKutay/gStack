// The loop of ran-up in a thread of its own, with the real PDCP, SDAP and N3 port. ran-cp, ran-slot
// with its UEs and the UPF run in three more threads; the UPF is a plain socket on the loopback
// device of a network of its own (the program runs itself again inside "unshare -Urn").

#include <gtest/gtest.h>
#include <linux/sock_diag.h>
#include <sched.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <thread>
#include <utility>
#include <vector>

#include "common/metrics/metrics.h"
#include "common/rt/guard.h"
#include "common/rt/thread.h"
#include "ran/gtpu/n3_port.h"
#include "tests/common/rt_guard/require.h"
#include "tests/ran/up/sim.h"
#include "tests/ran/up/support.h"

namespace gstack::ran {
namespace {

GSTACK_REQUIRE_RT_GUARD();

using namespace test;
using namespace std::chrono_literals;
using Steady = std::chrono::steady_clock;

cpu_set_t allowed_cpus;  // of the process when it started

// A packet that its sender leaves on another CPU than the one before it may overtake that one, so
// every thread stays where it is, as in src/gnb.
void stay_on_cpu(int n) {
  n %= CPU_COUNT(&allowed_cpus);
  size_t cpu = 0;
  while (!CPU_ISSET(cpu, &allowed_cpus) || n-- > 0) {
    ++cpu;
  }
  cpu_set_t one;
  CPU_ZERO(&one);
  CPU_SET(cpu, &one);
  GSTACK_ASSERT(sched_setaffinity(0, sizeof(one), &one) == 0);
}

// What the kernel has dropped because the socket was full: the machine was too slow.
size_t kernel_drops(int fd) {
  std::array<uint32_t, SK_MEMINFO_VARS> info{};
  socklen_t size = sizeof(info);
  GSTACK_ASSERT(getsockopt(fd, SOL_SOCKET, SO_MEMINFO, info.data(), &size) == 0);
  return info[SK_MEMINFO_DROPS];
}
size_t queued_bytes(int fd) {
  std::array<uint32_t, SK_MEMINFO_VARS> info{};
  socklen_t size = sizeof(info);
  GSTACK_ASSERT(getsockopt(fd, SOL_SOCKET, SO_MEMINFO, info.data(), &size) == 0);
  return info[SK_MEMINFO_RMEM_ALLOC];
}

// A thread that takes its objects with it: the pools belong to the thread that makes them.
class Runner {
 public:
  Runner(const char* name, std::function<void(const std::atomic<bool>&)> body)
      : body_(std::move(body)) {
    rt::ThreadSpec spec;
    spec.name = name;
    thread_.emplace(std::move(rt::Thread::start(
                                  spec,
                                  [](void* self, const std::atomic<bool>& stop) noexcept {
                                    static_cast<Runner*>(self)->body_(stop);
                                  },
                                  this))
                        .value());
  }
  Runner(const Runner&) = delete;
  Runner& operator=(const Runner&) = delete;
  ~Runner() = default;
  void request_stop() { thread_->request_stop(); }
  void join() { thread_->join(); }

 private:
  std::function<void(const std::atomic<bool>&)> body_;
  std::optional<rt::Thread> thread_;
};

// ran-up as src/gnb sets it up.
class UpThread {
 public:
  explicit UpThread(fakes::Rings& rings) : rings_(rings) {
    thread_.emplace("ran-up", [this](const std::atomic<bool>& stop) {
      stay_on_cpu(0);
      packets_ = std::make_unique<Pool>(2304, 16384);
      large_ = std::make_unique<Pool>(9344, 512);
      sdap_ = make_sdap();
      n3_ = std::move(make_n3_port({.local_address = ip(kGnb)}, **packets_, **large_, events_))
                .value();
      pdcp_ = make_drb_pdcp_factory(
          PdcpSide::Gnb, {.out = rings_.dl_sdu, .packets = **packets_, .large_packets = **large_});
      up_ = std::move(RanUp::create({.pdcp = *pdcp_,
                                     .sdap = *sdap_,
                                     .n3 = *n3_,
                                     .events = events_,
                                     .up_cmd = rings_.up_cmd,
                                     .ul_sdu = rings_.ul_sdu,
                                     .rlc_status = rings_.rlc_status,
                                     .dl_sdu = rings_.dl_sdu,
                                     .wake = *wake,
                                     .clock = clock_}))
                .value();
      n3_fd_.store(n3_->fd(), std::memory_order_release);
      const rt::RtScope scope;
      up_->run(stop);
    });
    while (n3_fd() < 0) {
      std::this_thread::yield();
    }
  }
  UpThread(const UpThread&) = delete;
  UpThread& operator=(const UpThread&) = delete;
  ~UpThread() { stop(); }

  void stop() {
    thread_->request_stop();
    wake->notify();
    thread_->join();
  }
  int n3_fd() const { return n3_fd_.load(std::memory_order_acquire); }

  std::unique_ptr<FdNotifier> wake = std::move(FdNotifier::create()).value();
  std::unique_ptr<FdNotifier> ran_cp = std::move(FdNotifier::create()).value();

 private:
  fakes::Rings& rings_;
  SlotClock clock_{SlotClock::Mode::realtime, 23'040'000, 11'520, 0};
  UpEvents events_{rings_.up_evt, *ran_cp};
  std::unique_ptr<Pool> packets_, large_;
  std::unique_ptr<ISdap> sdap_;
  std::unique_ptr<IN3Port> n3_;
  std::unique_ptr<IDrbPdcpFactory> pdcp_;
  std::unique_ptr<RanUp> up_;
  std::atomic<int> n3_fd_{-1};
  std::optional<Runner> thread_;
};

uint64_t now_us() {
  return static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::microseconds>(Steady::now().time_since_epoch())
          .count());
}

#if defined(__SANITIZE_THREAD__)
constexpr uint32_t kSlots = 2000;
#else
constexpr uint32_t kSlots = 8000;
#endif

// The four threads at work. Data runs both ways while keys, DRBs and UEs change.
TEST(Link, NothingIsLostOrReorderedWhileEverythingChanges) {
  enum Phase : int { kChange, kData, kDrain };
  std::atomic<int> phase{kChange};
  std::atomic<bool> cp_idle{false}, slot_idle{false};
  // Everybody keeps the pace of ran-slot, however slow the machine: no queue grows without end.
  std::atomic<uint32_t> slots{0};
  metrics::Counter& queue_full = metrics::counter("pdcp_tx_dropped", "queue");
  const uint64_t queue_full_before = queue_full.value();
  metrics::Counter& refused = metrics::counter("up_dropped", "n3_queue");
  const uint64_t refused_before = refused.value();
  auto rings = std::make_unique<fakes::Rings>();
  auto sim = std::make_unique<SimRings>();
  std::unique_ptr<SimSlot> slot;
  std::unique_ptr<SimCp> cp;
  SimUpf upf(*sim);
  size_t dl_drops = 0, ul_drops = 0;
  {
    UpThread up(*rings);
    Runner cp_thread("ran-cp", [&](const std::atomic<bool>& stop) {
      stay_on_cpu(1);
      SimEvents events;
      events.t_reordering_ms = kInf16;
      cp = std::make_unique<SimCp>(*rings, *sim, *up.wake, 1, 4, events);
      for (uint32_t done = 0; !stop.load();) {
        if (slots.load() == done) {
          std::this_thread::sleep_for(50us);
          continue;
        }
        ++done;
        const int now = phase.load();
        cp->step(now == kChange);
        cp_idle.store(now == kDrain && cp->idle());
      }
    });
    Runner slot_thread("ran-slot", [&](const std::atomic<bool>& stop) {
      stay_on_cpu(2);
      slot = std::make_unique<SimSlot>(*rings, *sim, *up.wake, 2,
                                       SimSlot::Options{.dl_sdus = 12, .ul_sdus = 6, .ul_new = 1});
      while (!stop.load()) {
        const bool data = phase.load() != kDrain;
        slot->step(now_us(), data);
        slot_idle.store(!data && slot->idle());
        ++slots;
        std::this_thread::sleep_for(250us);
      }
    });
    Runner upf_thread("upf", [&](const std::atomic<bool>& stop) {
      stay_on_cpu(3);
      Peer peer;
      const int bytes = 8'000'000;  // or what the machine allows
      setsockopt(peer.fd(), SOL_SOCKET, SO_RCVBUF, &bytes, sizeof(bytes));
      std::mt19937 random(3);
      Bytes datagram(16'384);
      for (uint32_t done = 0; !stop.load();) {
        upf.take_commands();
        // For a while only, or the DL would wait for a pause of the UEs
        ssize_t size = 0;
        for (int i = 0; i < 100 && size >= 0; ++i) {
          size = recv(peer.fd(), datagram.data(), datagram.size(), MSG_DONTWAIT);
          if (size > 0) {
            // TS 29.281 V17.5.0 figure 5.1-1, TS 38.415 V17.1.0 figure 5.5.2.2-1
            GSTACK_ASSERT(size >= 8);
            if (datagram[1] ==
                1) {  // Echo Request; without an answer the path has failed after 15 s
              peer.send(Bytes{0x32, 2, 0, 6, 0, 0, 0, 0, datagram[8], datagram[9], 0, 0, 14, 0});
            }
            if (datagram[1] != 0xFF) {
              continue;  // also an Error Indication for a UE that is gone
            }
            GSTACK_ASSERT(size > 16 && datagram[0] == 0x34 && datagram[11] == 0x85 &&
                          datagram[13] == 0x10);
            upf.receive(std::span(datagram).first(static_cast<size_t>(size)).subspan(16));
          }
        }
        const uint32_t now = slots.load();
        if (now == done || phase.load() == kDrain || queued_bytes(up.n3_fd()) > 50'000) {
          if (size < 0) {
            std::this_thread::sleep_for(50us);
          }
          continue;
        }
        done = now;
        for (auto& [id, flow] : upf.flows()) {
          for (auto i = random() % 4; flow.on && i > 0; --i) {
            const uint32_t teid = uint32_t{flow.ue.generation} << 20 |
                                  static_cast<uint32_t>(flow.ue.index) << 8 | flow.session;
            peer.send(dl_g_pdu(teid, flow.qfi, numbered(id, flow.next++)));
          }
        }
      }
      ul_drops = kernel_drops(peer.fd());
    });

    const auto wait_for_slots = [&slots](uint32_t n) {
      for (const uint32_t start = slots.load(); slots.load() - start < n;) {
        std::this_thread::sleep_for(1ms);
      }
    };
    wait_for_slots(kSlots);
    phase = kData;
    wait_for_slots(300);
    phase = kDrain;
    // Quiet for a while, so that nothing is in a socket or on its way through ran-up
    const auto deadline = Steady::now() + 120s;
    for (int quiet = 0; quiet < 50; ++quiet) {
      std::this_thread::sleep_for(20ms);
      if (!cp_idle || !slot_idle || queued_bytes(up.n3_fd()) != 0) {
        quiet = 0;
      }
      ASSERT_LT(Steady::now(), deadline) << "a procedure does not end";
    }
    for (Runner* const thread : {&cp_thread, &slot_thread, &upf_thread}) {
      thread->request_stop();
      thread->join();
    }
    up.stop();
    dl_drops = kernel_drops(up.n3_fd());
    rings.reset();  // before the pools
  }

  const auto goes_up = [](const std::vector<uint32_t>& numbers) {
    return std::adjacent_find(numbers.begin(), numbers.end(),
                              [](uint32_t a, uint32_t b) { return a >= b; }) == numbers.end();
  };
  size_t dl_sdus = 0, ul_sdus = 0, dl_missing = 0, ul_missing = 0;
  for (const auto& record : slot->records()) {
    for (const auto& [flow, numbers] : record->dl) {
      EXPECT_TRUE(goes_up(numbers)) << "DL SDUs came twice or in the wrong order";
      dl_sdus += numbers.size();
      if (record->rlc_am && flow == dl_flow(record->ue, record->qfi)) {
        dl_missing += numbers.back() - numbers.front() + 1 - numbers.size();
      }
    }
    const std::vector<uint32_t>& ul = upf.ul[record->ul_flow];
    ul_sdus += ul.size();
    EXPECT_TRUE(goes_up(ul)) << "UL SDUs came twice or in the wrong order";
    if (record->rlc_am && record->open) {
      ul_missing += record->ul_sent - ul.size();
    }
  }
  // Not one by ran-up without a reason
  EXPECT_LE(dl_missing, dl_drops + queue_full.value() - queue_full_before);
  EXPECT_LE(ul_missing, ul_drops + refused.value() - refused_before);
  EXPECT_GT(dl_sdus, 1000U);
  EXPECT_GT(ul_sdus, 1000U);
  for (const char* const what : {"add UE", "add DRB", "refresh", "reestablish", "applied"}) {
    EXPECT_GT(cp->count[what], 0U) << what;
  }
  std::printf("DL %zu SDUs, UL %zu SDUs, missing %zu and %zu, dropped by the kernel %zu and %zu\n",
              dl_sdus, ul_sdus, dl_missing, ul_missing, dl_drops, ul_drops);
}

class Waking : public testing::Test {
 protected:
  // Without a DRB ran-up looks at the clock once a second only, so what takes 20 rounds less than
  // 5 s has been woken.
  static constexpr int kRounds = 20;
  static constexpr auto kLimit = 5s;

  std::unique_ptr<fakes::Rings> rings = std::make_unique<fakes::Rings>();
  UpThread up{*rings};
};

TEST_F(Waking, ANotificationEndsTheSleep) {
  const auto start = Steady::now();
  for (int i = 0; i < kRounds; ++i) {
    UpCommand add = add_session({UeIndex{0}, static_cast<uint16_t>(i + 1)}, 5);
    add.tunnel.ul.peer = ip(kUpf6);  // refused, which ran-up reports
    std::this_thread::sleep_for(2ms);
    ASSERT_TRUE(rings->up_cmd.try_push(add));
    ASSERT_TRUE(rings->up_cmd.try_push(command(UpCommand::Type::RemoveUe, add.ue)));
    up.wake->notify();
    for (UpEvent event{}; event.type != UpEvent::Type::GtpErrorIndication;) {
      if (!rings->up_evt.try_pop(event)) {
        std::this_thread::yield();
      }
    }
  }
  EXPECT_LT(Steady::now() - start, kLimit);
}

TEST_F(Waking, ADatagramEndsTheSleep) {
  Peer peer;
  const auto start = Steady::now();
  for (int i = 0; i < kRounds; ++i) {
    std::this_thread::sleep_for(2ms);
    peer.send(dl_g_pdu(77, kQfi, Bytes{1}));  // nobody's: an Error Indication comes back
    EXPECT_TRUE(peer.receive().has_value());
  }
  EXPECT_LT(Steady::now() - start, kLimit);
}

TEST_F(Waking, SleepsWhenThereIsNothingToDo) {
  metrics::Histogram& turns = metrics::histogram("up_turn_us");
  std::this_thread::sleep_for(100ms);
  const uint64_t before = turns.snapshot().count;
  std::this_thread::sleep_for(500ms);
  EXPECT_LE(turns.snapshot().count - before, 3U);

  ASSERT_TRUE(rings->up_cmd.try_push(add_session(kUe, kSession)));
  ASSERT_TRUE(rings->up_cmd.try_push(add_drb(kUe, kSession, kDrb, 1)));
  up.wake->notify();
  std::this_thread::sleep_for(100ms);
  const auto start = Steady::now();
  const uint64_t with_drb = turns.snapshot().count;
  std::this_thread::sleep_for(500ms);
  const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(Steady::now() - start);
  EXPECT_LE(turns.snapshot().count - with_drb, static_cast<uint64_t>(ms.count()) + 5);
}

TEST_F(Waking, StopsAtOnce) {
  std::this_thread::sleep_for(10ms);
  const auto start = Steady::now();
  up.stop();
  EXPECT_LT(Steady::now() - start, 900ms);
}

}  // namespace
}  // namespace gstack::ran

int main(int argc, char** argv) {
  using gstack::ran::allowed_cpus;
  constexpr const char* kInside = "GSTACK_UP_TEST_INSIDE";
  // NOLINTNEXTLINE(concurrency-mt-unsafe): there is one thread
  if (std::getenv(kInside) == nullptr) {
    std::array<char, PATH_MAX> self{};
    if (readlink("/proc/self/exe", self.data(), self.size() - 1) < 0) {
      return 1;
    }
    setenv(kInside, "1", 1);  // NOLINT(concurrency-mt-unsafe)
    std::vector<const char*> command{"unshare", "-Urn", "--", self.data()};
    command.insert(command.end(), argv + 1, argv + argc);
    command.push_back(nullptr);
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast): execvp does not change its arguments
    execvp("unshare", const_cast<char* const*>(command.data()));
    std::perror("unshare");
    return 1;
  }
  GSTACK_ASSERT(sched_getaffinity(0, sizeof(allowed_cpus), &allowed_cpus) == 0);
  gstack::ran::test::set_up_network();  // leaves one CPU
  GSTACK_ASSERT(sched_setaffinity(0, sizeof(allowed_cpus), &allowed_cpus) == 0);
  testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
