#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "common/buffer/pool.h"
#include "common/rt/guard.h"
#include "common/types.h"
#include "ran/pdcp/drb.h"
#include "ran/pdcp/pdcp.h"

namespace gstack::ran::test {

using Bytes = std::vector<uint8_t>;

inline constexpr UeKey kUe{UeIndex{3}, 7};
inline constexpr DrbId kDrb = 5;
inline constexpr uint16_t kEpoch = 1;

// With TSan the long simulations run one case in so many: it is many times slower, and all of them
// are one thread.
#if defined(__SANITIZE_THREAD__)
inline constexpr uint32_t kFewer = 2;
#else
inline constexpr uint32_t kFewer = 1;
#endif

// A pool with its memory. It aborts at the end if a right to one of its blocks was lost.
class Pool {
 public:
  Pool(uint32_t block_bytes, uint32_t blocks);
  BufferPool& operator*() noexcept { return *pool_; }
  // headroom: unused bytes in front; behind the data is what the block has left.
  BufferPtr buffer(std::span<const uint8_t> bytes, uint32_t headroom = 0);
  // Takes all free blocks out of the pool.
  std::vector<BufferPtr> drain();
  size_t free_blocks() { return drain().size(); }

 private:
  AlignedVector<std::byte> memory_;
  std::unique_ptr<BufferPool> pool_;
};

struct Delivered {
  uint16_t epoch;
  uint32_t count;
  Bytes sdu;
  friend bool operator==(const Delivered&, const Delivered&) = default;
};

class Sink final : public IDrbSink {
 public:
  void on_drb_sdu(const BearerId& bearer, uint32_t count, BufferPtr sdu) noexcept override;
  void on_drb_integrity_failure(const BearerId& bearer, uint32_t count) noexcept override;
  void on_count_threshold(const BearerId& bearer, uint32_t count) noexcept override;

  std::vector<Delivered> sdus;
  std::vector<uint32_t> failures;    // COUNT
  std::vector<uint32_t> thresholds;  // COUNT
  bool drops = false;                // nothing is kept, for measurements
  bool keep_buffers = false;         // the SDUs stay in their blocks, as they do until sendmmsg()
  std::vector<BufferPtr> buffers;
};

struct Pdu {
  uint16_t epoch;
  uint32_t sn;
  uint32_t arrival_us;
  Bytes bytes;
};

PdcpConfig am_config();  // 18 bits, no SDAP header
PdcpConfig um_config();  // 12 bits
// Different keys for ciphering and integrity protection.
SecurityConfig security(NeaId nea, NiaId nia, bool integrity, uint8_t seed);

// The PDCP entity of a DRB at one end of the radio link. All calls run under rt_guard.
class End {
 public:
  struct Setup {
    PdcpSide side = PdcpSide::Gnb;
    PdcpConfig config = am_config();
    SecurityConfig security = test::security(NeaId::Nea2, NiaId::Nia2, true, 1);
    uint32_t first_count = 0;
    IHeaderCompressor* compressor = nullptr;
    uint32_t small_blocks = 2048, large_blocks = 16;
    size_t tx_sdus = 0;  // 0: as many as there are blocks
    size_t rx_copies = SIZE_MAX;
    DrbId drb = kDrb;
  };
  explicit End(const Setup& setup);
  ~End();
  End(const End&) = delete;
  End& operator=(const End&) = delete;

  void send(std::span<const uint8_t> sdu, uint32_t arrival_us = 0);
  size_t pump(uint32_t budget = UINT32_MAX);
  // pump() until nothing comes any more. The ring keeps the PDUs.
  size_t pump_all();
  // What is in the ring, as RLC takes it: only messages of the present epoch are read (9.5).
  std::vector<Pdu> take();
  // pump() and take() until nothing comes any more; RLC has always sent everything.
  std::vector<Pdu> take_all();
  // The number of messages in the ring that were of another epoch.
  size_t stale() const noexcept { return stale_; }

  void receive(std::span<const uint8_t> pdu) { receive(pdu, drb().rx.active_epoch()); }
  void receive(std::span<const uint8_t> pdu, uint16_t epoch);
  void tick(uint64_t now_us);
  void delivered(uint32_t sn);
  void fill(uint32_t bytes);

  void reestablish(uint16_t epoch, const SecurityConfig& config);
  void tx_barrier(uint16_t epoch);
  void rx_barrier(uint16_t epoch);

  BearerId bearer(uint16_t epoch) const noexcept {
    return {.ue = kUe, .lcid = drb_lcid(setup_.drb), .epoch = epoch};
  }
  pdcp::DrbEntity& drb() noexcept { return *drb_; }
  pdcp::DrbShared& shared() noexcept { return *shared_; }

  Pool small, large;        // pkt_up, pkt_up_large
  Pool blocks{16384, 512};  // tb_ul
  Sink sink;
  std::unique_ptr<DlSduRing> ring = std::make_unique<DlSduRing>();

 private:
  const Setup setup_;
  std::unique_ptr<pdcp::DrbShared> shared_;
  std::unique_ptr<pdcp::DrbEntity> drb_;
  size_t stale_ = 0;
};

// Calls of pump() without a result after which there is nothing left: one that sets keys free or
// gives buffers back may write nothing.
inline constexpr int kIdleCalls = 20;

Bytes bytes_of(uint32_t number, size_t size);  // number is in the first four of them

}  // namespace gstack::ran::test
