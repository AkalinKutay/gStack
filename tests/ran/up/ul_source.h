#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "ran/api/interfaces.h"
#include "ran/api/rings.h"
#include "ran/pdcp/pdcp.h"
#include "tests/ran/up/support.h"

namespace gstack::ran::test {

// The messages of ul_sdu as UEs cause them. Their PDCP makes the PDUs. MAC and
// RLC of the gNB leave them where they came, one behind the other in a transport block; a PDU that
// goes on in the next block is put together in a block of pkt_slot or pkt_slot_large
// (ran-protocols.md 9.3). Belongs to one thread, except that the rights to its blocks may be
// dropped anywhere.
class UlSource {
 public:
  struct Options {
    bool integrity = true;
    uint32_t block_bytes = 14'081;  // the largest transport block (9.1)
    // tb_ul, without what L1 may hold (9.3), pkt_slot and pkt_slot_large (9.1)
    uint32_t transport_blocks = 256, small_blocks = 6672, large_blocks = 472;
    size_t drbs = 1;  // of every UE: kDrb with the flow kQfi and those that follow
  };
  UlSource(size_t ues, const Options& options);
  ~UlSource();
  UlSource(const UlSource&) = delete;
  UlSource& operator=(const UlSource&) = delete;

  static UeKey key(size_t ue) { return {UeIndex{static_cast<uint16_t>(ue)}, 1}; }

  static UpCommand add_drb_command(size_t ue, size_t drb, bool integrity);

  // The PDU of an SDU of the UE on one of its DRBs, counted from 0; its first 8 bytes, if it has
  // them, are the stamp. An empty message (no buffer): there was no block.
  RlcRxSdu make(size_t ue, size_t bytes, uint64_t stamp = 0, size_t drb = 0);
  // What the UE sends next is in another transport block; so it is if this one is full.
  void end_block(size_t ue) { ues_[ue].block.reset(); }

  struct Held {
    size_t transport = 0, small = 0, large = 0;
  };
  // Blocks that somebody else has at present, and the most that this function has found.
  Held held();
  const Held& most_held() const { return most_held_; }
  size_t failures() const { return failures_; }  // for want of a block

 private:
  class Sink final : public IDrbSink {
    void on_drb_sdu(const BearerId&, uint32_t, BufferPtr) noexcept override {}
    void on_drb_integrity_failure(const BearerId&, uint32_t) noexcept override {}
    void on_count_threshold(const BearerId&, uint32_t) noexcept override {}
  };
  struct Ue {
    std::vector<DrbPdcp> drbs;
    BufferPtr block;
    uint32_t used = 0;
  };
  // Keeps a right to every block that it gives out until nobody else has one.
  struct Store {
    Store(uint32_t block_bytes, uint32_t blocks) : pool(block_bytes, blocks) {}
    BufferPtr take();
    size_t count();  // of blocks that others have

    Pool pool;
    std::vector<BufferPtr> taken;
  };

  const uint32_t block_bytes_;
  Sink sink_;
  Pool packets_{2304, 256}, large_packets_{9344, 4};
  std::unique_ptr<DlSduRing> pdus_ = std::make_unique<DlSduRing>();
  std::unique_ptr<IDrbPdcpFactory> factory_;
  Store transport_, small_, large_;
  std::vector<Ue> ues_;
  Held most_held_;
  size_t failures_ = 0;
};

}  // namespace gstack::ran::test
