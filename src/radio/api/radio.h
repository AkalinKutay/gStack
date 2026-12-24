#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>

#include "common/result.h"
#include "common/rt/rt_path.h"
#include "common/time/slot_clock.h"
#include "common/time/slot_point.h"
#include "common/types.h"

namespace gstack::rt {
struct ThreadSpec;  // common/rt
}  // namespace gstack::rt

namespace gstack::radio {

struct RadioConfig {
  double sample_rate_hz = 0, master_clock_hz = 0;
  double tx_freq_hz = 0, rx_freq_hz = 0, tx_gain_db = 0, rx_gain_db = 0;
  double tx_bandwidth_hz = 0, rx_bandwidth_hz = 0;  // 0: chosen by the driver
  std::string rx_antenna;                           // TX/RX | RX2
  std::string clock_source, time_source;            // internal | external
  std::string wire_format;                          // sc16 | sc12
  uint32_t samples_per_packet = 0;                  // divides the slot (platform.md 1.2)
  uint32_t slot_samples = 0;
  uint32_t tx_lead_samples = 0, tx_tail_samples = 0;  // zeros around a burst (platform.md 1.3)
  uint32_t tx_min_lead_us = 0;                        // with less time left transmit() is late
  int32_t tx_rx_offset_samples = 0;                   // calibration, per sample rate (3.4)
  std::string device_args;
};

class ChannelHub;  // radio/loopback

// Filled by the application; a driver reads only its own fields.
struct RadioEnv {
  const SlotClock* clock = nullptr;                  // uhd: host time <-> sample time
  SlotClock::Mode time = SlotClock::Mode::realtime;  // file, loopback: radio.time (4.7)
  const rt::ThreadSpec* usb_evt = nullptr;  // uhd: thread settings for multi_usrp::make (2.4)
  const rt::ThreadSpec* uhd_log = nullptr;  // uhd: thread settings for its log threads (2.4)
  std::shared_ptr<ChannelHub> hub;          // loopback
  uint32_t hub_endpoint = 0;                // loopback: 0 gNB, 1... test UEs
  std::string rx_path, tx_path;             // file: SigMF recordings
};

struct RadioCaps {
  double actual_sample_rate_hz = 0, actual_master_clock_hz = 0;
  uint32_t rx_packet_samples = 0;  // receive() is called with this many samples
  bool realtime = false;           // false: stepped time (3.3)
};

enum class RxStatus : uint8_t { ok, gap, timeout, restarted, stopped, device_error };
struct RxResult {
  RxStatus status;
  SampleTime time;
  uint32_t lost_samples;
};

struct TxRange {
  uint32_t begin, end;  // on air, relative to the chunk
};
struct TxChunk {
  SampleTime time;
  std::span<const cs16> samples;  // one slot
  std::array<TxRange, 2> active;  // with the zeros around the burst
  uint8_t n_active;               // 0: silent slot
  bool burst_continues;           // the last range goes on in the next slot
};
// late: the slot was not sent; it is the only one that is lost.
enum class TxStatus : uint8_t { ok, late, timeout, stopped, device_error };

// tx_late: sent, but it reached the device after its time.
enum class RadioEventType : uint8_t {
  tx_late,
  tx_underflow,
  tx_sequence_error,
  burst_ack,
  rx_overflow,
  rx_sequence_error,
  ref_unlocked,
  lo_unlocked
};
struct RadioEvent {
  RadioEventType type;
  SampleTime time;
};

// One radio, whatever is behind it (platform.md 3.1). receive(), transmit() and wait_event() belong
// to one thread each; the other calls to the set-up thread while those three threads do not run.
// A restart is stop(), open() and start() on the same object.
//
// In stepped mode receive() waits without a limit until the samples were sent, the own ones
// included. Therefore stop() may come from another thread while receive() or transmit() waits; they
// return `stopped`. Events do not follow the sample time then: a stepped caller takes them with
// wait_event(event, 0) at a fixed place of its loop.
class Radio {
 public:
  virtual ~Radio() = default;

  virtual Result<RadioCaps> open(const RadioConfig& config) = 0;

  // first_rx: time of the first RX sample. If the device had to begin at a later slot boundary, the
  // first receive() reports it as `restarted`. Realtime mode returns after the first packet was
  // checked, stepped mode at once: the caller may have to start the other endpoints first.
  virtual Result<void> start(SampleTime first_rx) = 0;
  virtual void stop() noexcept = 0;

  // The next dst.size() samples. deadline_ns is on the axis of SlotClock::now_ns(); once it passed
  // without data the result is `timeout`.
  //   ok, gap        time belongs to dst[0]. gap: lost_samples of them never came and are zero
  //   restarted      no data: the stream goes on at `time`, everything before it is lost
  //   all others     no data
  // dst is written only for ok and gap.
  GSTACK_RT virtual RxResult receive(std::span<cs16> dst, int64_t deadline_ns) noexcept = 0;

  // Called for every slot, also for silent ones.
  GSTACK_RT virtual TxStatus transmit(const TxChunk& chunk) noexcept = 0;

  // Blocks for timeout_ms at most; false: no event.
  GSTACK_RT virtual bool wait_event(RadioEvent& event, uint32_t timeout_ms) noexcept = 0;
};

Result<std::unique_ptr<Radio>> make_radio(std::string_view driver,  // uhd | file | loopback
                                          const RadioEnv& env);

}  // namespace gstack::radio
