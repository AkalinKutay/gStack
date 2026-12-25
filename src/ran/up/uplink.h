#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "common/buffer/buffer_ptr.h"
#include "common/metrics/metrics.h"
#include "common/rt/rt_path.h"
#include "ran/api/interfaces.h"
#include "ran/up/drb_set.h"
#include "ran/up/queues.h"

namespace gstack::ran::up {

inline constexpr size_t kBatch = 32;  // packets of a system call (ran-protocols.md 11)

// What may wait for N3 and how fast it goes there (ran-protocols.md 9.3). A UE can fill its
// transport blocks with SDUs of one byte: without these limits they would take all the time of
// ran-up, and every block of tb_ul while they wait.
struct UplinkLimits {
  // Blocks that the packets lie in: of tb_ul, of pkt_slot and pkt_up, of the two large pools.
  // Every UE may have one block more, see push().
  uint32_t transport_blocks = 80;
  uint32_t small_blocks = 512;
  uint32_t large_blocks = 32;
  // At the peak rate 111 IP packets of 40 bytes come in 1 ms.
  uint32_t packets_per_ms = 112;
  uint32_t saved_packets = 1024;  // that may go at once after a pause
  // More than these blocks hold with 472 SDUs in each transport block (2.7):
  // (80 + 32) * 472 + 512 + 32 = 53 408
  size_t packets = 65536;
};

// UL packets on the way from SDAP to N3. Sending is most of the work on a packet, so a DRB that
// delivers thousands of them at once, when a missing one has come, waits here in a queue of its
// own while the others go on.
class Uplink {
 public:
  Uplink(IN3Port& n3, const UplinkLimits& limits);
  Uplink(const Uplink&) = delete;
  Uplink& operator=(const Uplink&) = delete;
  ~Uplink() = default;

  // Whose packets come from this place. Its queue is empty.
  GSTACK_RT void open(size_t place, UeKey ue, PduSessionId session) noexcept;
  // Drops the packet if it brings one more block and its UE has as many waiting as there are places
  // left: one UE gets half of them, n that fill the queue together 1/(n + 1) each. Beyond that a UE
  // gets one block, for a DRB of which nothing waits: its call goes on, whatever its other DRBs or
  // the other UEs send.
  GSTACK_RT void push(size_t place, Qfi qfi, BufferPtr sdu) noexcept;

  GSTACK_RT const DrbSet& waiting() const noexcept { return packets_.waiting(); }

  // Counts the packets that may go by now.
  GSTACK_RT void refill(uint64_t now_us) noexcept;
  GSTACK_RT bool may_send() const noexcept { return credit_ > 0; }
  GSTACK_RT uint64_t may_send_at_us() const noexcept;

  // One batch, whether the rate allows it or not. Something is waiting: a few packets of each DRB
  // in turn, or those of one DRB.
  GSTACK_RT void send_batch() noexcept;
  GSTACK_RT void send_batch_of(size_t place) noexcept;

 private:
  static constexpr size_t kInTurn = 8;
  static constexpr int64_t kPerPacket = 1000;  // of credit_: what a rate of 1/ms gives in 1 us
  static constexpr size_t kBlockKinds = 3;

  struct Packet {
    BufferPtr sdu;
    Qfi qfi = 0;
  };
  struct Origin {
    UeKey ue = kNoUe;
    PduSessionId session = 0;
  };
  class Batch;

  static size_t kind_of(const BufferBlock& block) noexcept;
  // first: nothing of this DRB waits. false: the packet has to go.
  bool take_block(size_t place, size_t kind, bool first) noexcept;
  void give_block(size_t place, size_t kind) noexcept;
  void move_to(Batch& batch, size_t place) noexcept;
  void send(const Batch& batch) noexcept;

  IN3Port& n3_;
  Queues<Packet> packets_;
  std::array<Origin, kPlaces> origins_{};
  size_t turn_ = 0;  // of the DRB at this place or behind it

  // Packets of one DRB that follow each other in the same block count it once.
  using Blocks = std::array<uint32_t, kBlockKinds>;
  struct Share {
    Blocks waiting{};
    // The DRB that has the block beyond the limits. It is the first of its blocks.
    size_t extra_at = kPlaces;  // kPlaces: none
  };
  const Blocks limits_;
  Blocks waiting_blocks_{};
  std::array<Share, kMaxUe> shares_{};  // by the index of the UE
  metrics::Counter& dropped_ = metrics::counter("up_dropped", "n3_queue");

  const int64_t packets_per_ms_, max_credit_;
  int64_t credit_ = 0;
  uint64_t refilled_us_ = 0;
};

}  // namespace gstack::ran::up
