#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <vector>

#include "common/buffer/buffer_ptr.h"
#include "common/buffer/pool.h"
#include "common/rt/guard.h"
#include "common/types.h"
#include "ran/api/rings.h"
#include "ran/api/types.h"

namespace gstack::ran::fakes {

// The order in which ran-cp writes the two commands of an epoch (9.5, "Kabul kuralı"): the thread
// that receives the first message of the epoch gets its command first. The fakes of a test read one
// ring after the other and would miss a mistake; it shows in seq.
class CommandOrder {
 public:
  // first: this command has to be written before the other one.
  void add(UeKey ue, uint16_t epoch, uint32_t seq, bool first);

 private:
  struct Written {
    std::optional<uint32_t> last_first, first_second;
  };
  std::map<std::tuple<UeIndex, uint16_t, uint16_t>, Written> epochs_;
};

// The RLC mode of a DRB, which ran-slot has from l2_cmd and PDCP from up_cmd. PDCP takes the data
// off its buffer by the reports of RLC, and those differ between AM and UM (ran-protocols.md 3.4).
class BearerModes {
 public:
  // The command that is read second is compared with the first.
  void add(UeKey ue, DrbId drb, uint16_t epoch, bool rlc_am);

 private:
  std::map<std::tuple<UeIndex, uint16_t, DrbId, uint16_t>, bool> rlc_am_;
};

// What the fakes of one test share. A fake keeps its calls with their arguments, takes faults for
// coming calls and aborts (GSTACK_ASSERT) when the module under test breaks a rule of
// ran-protocols.md or phy.md 6. All fakes of a test run in one thread. Their methods for the
// real-time path suspend rt_guard, so the caller may be inside an RtScope.
class FakeRan {
 public:
  explicit FakeRan(uint32_t blocks = 1024);

  // At the start of every call: "<fake>.<method>".
  void record(std::string_view call);
  // For runs of many slots.
  void stop_recording() noexcept { recording_ = false; }

  // A buffer with these bytes and unused room around them. The pool aborts at the end of the test
  // if a right to one of its blocks was lost.
  BufferPtr buffer(std::span<const uint8_t> bytes, uint32_t headroom = 0);
  static constexpr uint32_t kBlockBytes = 2304;  // pkt_* (9.1)

  std::vector<std::string> calls;
  CommandOrder order;
  BearerModes modes;

 private:
  const std::thread::id thread_ = std::this_thread::get_id();
  bool recording_ = true;
  AlignedVector<std::byte> memory_;
  std::unique_ptr<BufferPool> pool_;
};

// Coming calls of one method that fail.
class Faults {
 public:
  // After `skip` calls that work, `count` calls fail.
  void fail(size_t count = 1, size_t skip = 0);
  // For the fake, once per call.
  bool next();

 private:
  std::deque<bool> plan_;
};

// Aborts if a fake is entered again before a call to it, or a callback made by it, has returned.
class Entered {
 public:
  Entered(bool& busy, [[maybe_unused]] const char* what) : busy_(busy) {
    GSTACK_ASSERT(!busy && "called again from inside a callback");
    busy_ = true;
  }
  ~Entered() { busy_ = false; }
  Entered(const Entered&) = delete;
  Entered& operator=(const Entered&) = delete;

 private:
  bool& busy_;
};

// The nine rings of ran-protocols.md 10.2. Rights that are still in them are given back at the end.
struct Rings {
  Rings() = default;
  ~Rings();
  Rings(const Rings&) = delete;
  Rings& operator=(const Rings&) = delete;

  DlSduRing dl_sdu;
  DlSrbRing dl_srb;
  UlSduRing ul_sdu;
  UlSrbRing ul_srb;
  RlcStatusRing rlc_status;
  L2CommandRing l2_cmd;
  L2EventRing l2_evt;
  UpCommandRing up_cmd;
  UpEventRing up_evt;
};

// epoch counts modulo 2^16.
constexpr bool newer_epoch(uint16_t epoch, uint16_t than) noexcept {
  return static_cast<int16_t>(static_cast<uint16_t>(epoch - than)) > 0;
}

// Drops the right in a command, if its type has one.
void drop(const L2Command& command);

std::vector<uint8_t> copy_of(std::span<const uint8_t> bytes);

}  // namespace gstack::ran::fakes
