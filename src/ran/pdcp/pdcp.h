#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>

#include "common/buffer/pool.h"
#include "common/rt/rt_path.h"
#include "ran/api/interfaces.h"
#include "ran/api/rings.h"

// PDCP of the DRBs (ran-up) and of the SRBs (ran-cp): TS 38.323 V17.5.0, ran-protocols.md 4
// and 9.5. What is given to the two functions outlives the factory, and the factory outlives its
// entities.
namespace gstack::ran {

// Which end of the radio link the entities are. The test UE runs the same code with the directions
// of the keys and of the SDAP headers exchanged.
enum class PdcpSide : uint8_t { Gnb, Ue };

// Where the DRBs with ROHC get their compressor (4.6); one object serves both directions.
class ICompressorSource {
 public:
  virtual ~ICompressorSource() = default;
  // nullptr: none is left.
  GSTACK_RT virtual IHeaderCompressor* open(const PdcpConfig&) noexcept = 0;
  GSTACK_RT virtual void close(IHeaderCompressor*) noexcept = 0;
};

struct DrbPdcpResources {
  DlSduRing& out;  // dl_sdu; the entities of this factory are its only producer
  // pkt_up and pkt_up_large (9.1): copies of SDUs that wait for their turn, Control PDUs, output of
  // the decompressor
  BufferPool& packets;
  BufferPool& large_packets;
  ICompressorSource* compressors = nullptr;  // nullptr: ROHC is never configured
};

// Below the size of the pools (9.1): the rest is for the N3 port, which reads into blocks of pkt_up
// before anybody knows whose packet it is, for packets on their way to its socket and for Control
// PDUs.
struct DrbPdcpLimits {
  size_t drbs = kMaxUe * kMaxDrb;
  // Blocks of pkt_up and pkt_up_large that SDUs of all senders hold, until RLC has given them up.
  // How they are shared, and how many it takes for the DRBs: TxBuffers (drb.h).
  size_t tx_sdus = 14336;
  size_t tx_large_sdus = 384;
  size_t rx_copies = 1024;  // of SDUs that wait for a missing one (9.3)
};

// Every call of an entity ends soon, whatever the UE has done, and leaves the rest to later calls.
// So pump() may write less than its budget, and tick() with pump() after it has to go on while
// nothing else happens.
//
// close() delivers what still waits for a missing SDU to the sink first (TS 38.323 5.1.3), up to
// 256 SDUs.
std::unique_ptr<IDrbPdcpFactory> make_drb_pdcp_factory(PdcpSide side,
                                                       const DrbPdcpResources& resources,
                                                       const DrbPdcpLimits& limits = {});

// packets, large_packets: pkt_cp and pkt_cp_large, for messages that wait for their turn: up to 384
// and 96 blocks. The rest is for the messages of RRC (9.1).
std::unique_ptr<ISrbPdcpFactory> make_srb_pdcp_factory(PdcpSide side, DlSrbRing& out,
                                                       BufferPool& packets,
                                                       BufferPool& large_packets);

}  // namespace gstack::ran
