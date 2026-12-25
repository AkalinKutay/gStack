#include "phy/processor/cpu_l1.h"

#include <atomic>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <utility>

#include "common/rt/guard.h"
#include "common/rt/thread.h"
#include "common/rt/thread_plan.h"
#include "phy/common/limits.h"
#include "phy/ofdm/symbol_timing.h"
#include "phy/processor/control_chain.h"
#include "phy/processor/cpu_l1_rings.h"
#include "phy/processor/dl_indications.h"
#include "phy/processor/dl_transmitter.h"
#include "phy/processor/ul_uplink.h"

namespace gstack::phy {
namespace {

Error invalid(const std::string& what) { return Error{Errc::invalid_argument, "CpuL1: " + what}; }

class CpuL1 final : public L1 {
 public:
  explicit CpuL1(const L1Options& options) noexcept : options_(options) {}
  CpuL1(const CpuL1&) = delete;
  CpuL1& operator=(const CpuL1&) = delete;
  ~CpuL1() override { CpuL1::close(); }

  Result<void> open(const L1Ports& ports) override;
  void close() noexcept override;
  Notifier& dl_notifier() noexcept override { return opened().rings.dl; }
  Notifier& ul_notifier() noexcept override { return opened().rings.rx; }
  void step(SlotPoint dl_due) noexcept override;
  uint32_t dl_budget_us() const noexcept override {
    return parts_ == nullptr ? 0 : parts_->control.dl_budget_us();
  }

 private:
  // What open() makes. The threads work with it, so they are the last members and end first.
  struct Parts {
    Parts(const L1Options& options, const L1Ports& l1_ports, const CpuL1Rings::SpinUs& spin)
        : ports(l1_ports),
          rings(spin),
          indications(ports),
          transmitter(options, ports, indications),
          control(options, ports, rings, indications, transmitter) {}

    const L1Ports ports;
    CpuL1Rings rings;
    DlIndications indications;
    DlTransmitter transmitter;
    ControlChain control;
    std::unique_ptr<CpuUplink> uplink;

    std::atomic<uint32_t> steps{0};  // that l1-dl has finished
    Notifier step_done{0};           // of the thread that calls step()

    std::optional<rt::Thread> dl_thread, rx_thread, ul_thread;
  };

  Parts& opened() noexcept {
    GSTACK_ASSERT(parts_ != nullptr && "open() comes first");
    return *parts_;
  }

  template <auto kLoop>
  Result<void> start(const rt::ThreadSpec& spec, std::optional<rt::Thread>& thread);

  // The loops of the threads.
  GSTACK_RT void run_dl(const std::atomic<bool>& stop) noexcept;
  GSTACK_RT void run_rx(const std::atomic<bool>& stop) noexcept { parts_->uplink->run_rx(stop); }
  GSTACK_RT void run_ul(const std::atomic<bool>& stop) noexcept { parts_->uplink->run_ul(stop); }

  GSTACK_RT void sleep_dl(uint32_t seen) noexcept;
  void run_step(SlotPoint due) noexcept;
  void finish_control() noexcept;

  static void end(std::optional<rt::Thread>& thread, Notifier& notifier) noexcept;

  const L1Options options_;
  std::unique_ptr<Parts> parts_;
};

Result<void> CpuL1::open(const L1Ports& ports) {
  if (parts_ != nullptr) {
    return Error{Errc::invalid_state, "CpuL1 is open already"};
  }
  const rt::ThreadSpec* const dl = options_.threads->find("l1-dl");
  const rt::ThreadSpec* const rx = options_.threads->find("l1-rx");
  const rt::ThreadSpec* const ul = options_.threads->find("l1-ul");
  if (dl == nullptr || rx == nullptr || ul == nullptr) {
    return Error{Errc::not_found, "the thread plan has no l1-dl, l1-rx or l1-ul"};
  }
  parts_ = std::make_unique<Parts>(
      options_, ports, CpuL1Rings::SpinUs{.dl = dl->spin_us, .rx = rx->spin_us, .ul = ul->spin_us});

  Result<std::unique_ptr<CpuUplink>> uplink = CpuUplink::open(options_, ports, parts_->rings);
  if (!uplink) {
    parts_.reset();
    return uplink.error();
  }
  parts_->uplink = std::move(uplink).value();

  Result<void> started = start<&CpuL1::run_ul>(*ul, parts_->ul_thread);
  if (started) {
    started = start<&CpuL1::run_rx>(*rx, parts_->rx_thread);
  }
  if (started) {
    started = start<&CpuL1::run_dl>(*dl, parts_->dl_thread);
  }
  if (!started) {
    close();
  }
  return started;
}

template <auto kLoop>
Result<void> CpuL1::start(const rt::ThreadSpec& spec, std::optional<rt::Thread>& thread) {
  Result<rt::Thread> started = rt::Thread::start(
      spec,
      [](void* ctx, const std::atomic<bool>& stop) noexcept {
        // Also where a plan without priorities runs the loop, as in the tests.
        const rt::RtScope scope;
        (static_cast<CpuL1*>(ctx)->*kLoop)(stop);
      },
      this);
  if (!started) {
    return started.error();
  }
  thread.emplace(std::move(started).value());
  return {};
}

void CpuL1::close() noexcept {
  if (parts_ == nullptr) {
    return;
  }
  // In the direction of the control chain: a thread may still wait for the one behind it.
  end(parts_->dl_thread, parts_->rings.dl);
  end(parts_->rx_thread, parts_->rings.rx);
  end(parts_->ul_thread, parts_->rings.ul);
  // If there was no Stop: no more ticks, and a message in phy_dl still has rights to its TBs.
  parts_->ports.running.store(false, std::memory_order_release);
  parts_->transmitter.stop();
  parts_.reset();
}

void CpuL1::end(std::optional<rt::Thread>& thread, Notifier& notifier) noexcept {
  if (thread) {
    thread->request_stop();
    notifier.notify();
    thread->join();
  }
}

void CpuL1::run_dl(const std::atomic<bool>& stop) noexcept {
  Parts& parts = *parts_;
  for (;;) {
    const uint32_t seen = parts.rings.dl.prepare();
    if (stop.load(std::memory_order_acquire)) {
      return;
    }
    if (options_.realtime) {
      // The messages first: what L2 has written before a Stop is sent, unless both come between
      // these two calls (phy.md 6.4).
      const bool has_sent = parts.transmitter.serve();
      if (!parts.control.serve() && !has_sent) {
        sleep_dl(seen);
      }
    } else if (SlotPoint due{}; parts.rings.l1_step.try_pop(due)) {
      run_step(due);
    } else {
      parts.rings.dl.wait(seen);
    }
  }
}

void CpuL1::sleep_dl(uint32_t seen) noexcept {
  const int64_t wake_ns = parts_->transmitter.wake_ns();
  if (wake_ns == std::numeric_limits<int64_t>::max()) {
    parts_->rings.dl.wait(seen);
  } else {
    static_cast<void>(parts_->rings.dl.wait_until(seen, wake_ns));
  }
}

// phy.md 6.5: the slots, then the requests, then the Step that makes the other threads empty their
// rings.
void CpuL1::run_step(SlotPoint due) noexcept {
  parts_->transmitter.send_until(due);
  finish_control();
  parts_->control.pass_step();
  finish_control();
  parts_->steps.fetch_add(1, std::memory_order_release);
  parts_->step_done.notify();
}

// Ends without a look at stop: close() ends the other threads only when this one is gone.
void CpuL1::finish_control() noexcept {
  for (;;) {
    const uint32_t seen = parts_->rings.dl.prepare();
    while (parts_->control.serve()) {
    }
    if (!parts_->control.is_busy()) {
      return;
    }
    parts_->rings.dl.wait(seen);
  }
}

void CpuL1::step(SlotPoint dl_due) noexcept {
  GSTACK_ASSERT(!options_.realtime);
  Parts& parts = opened();
  // relaxed: only a step changes it, and the last one is over.
  const uint32_t before = parts.steps.load(std::memory_order_relaxed);
  GSTACK_ASSERT(parts.rings.l1_step.try_push(dl_due));
  parts.rings.dl.notify();
  for (;;) {
    const uint32_t seen = parts.step_done.prepare();
    if (parts.steps.load(std::memory_order_acquire) != before) {
      return;
    }
    parts.step_done.wait(seen);
  }
}

}  // namespace

Result<std::unique_ptr<L1>> make_cpu_l1(const L1Options& options) {
  if (options.threads == nullptr) {
    return invalid("no thread plan");
  }
  if (options.max_carrier_n_rb == 0 || options.max_carrier_n_rb > kMaxCarrierRb) {
    return invalid(std::to_string(options.max_carrier_n_rb) + " resource blocks");
  }
  if (!is_ofdm_fft_size(options.max_fft_size)) {
    return invalid("FFT size " + std::to_string(options.max_fft_size));
  }
  // PUSCH and PUCCH combine up to two antennas.
  if (options.max_n_tx != 1 || options.max_n_rx == 0 || options.max_n_rx > 2) {
    return invalid(std::to_string(options.max_n_tx) + " TX and " +
                   std::to_string(options.max_n_rx) + " RX antennas");
  }
  return std::unique_ptr<L1>(new CpuL1(options));
}

}  // namespace gstack::phy
