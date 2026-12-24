#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>

#include "common/buffer/pool.h"
#include "common/result.h"
#include "ran/api/config.h"
#include "ran/api/interfaces.h"

// The gNB's end of N3: GTP-U over UDP, TS 29.281 V17.5.0, ran-protocols.md 7.3.
namespace gstack::ran {

struct N3Options {
  size_t tunnels = kMaxUe * kMaxDrb;  // a PDU session has a DRB at least
  // Supervision of the paths (7.2.1, 11, 12)
  uint32_t echo_interval_s = 60;  // not less than 60
  uint32_t t3_response_ms = 3000;
  uint32_t n3_requests = 5;  // the first one included
  // What a 1 Gb/s N6 delivers while ran-up is away for 10 ms. The kernel grants no more than
  // net.core.rmem_max; if that is less, a warning is logged.
  int receive_buffer_bytes = 1'250'000;
};

// Opens the socket. Afterwards the port belongs to one thread, ran-up, the owner of both pools; it
// may be destroyed by another one once ran-up has ended. Pools and sink outlive it.
//   packets, large_packets  pkt_up and pkt_up_large (9.1). The port keeps up to 32 blocks of
//                           packets, into which the next datagrams go. An SDU has 128 bytes in
//                           front of it for the headers of SDAP and PDCP, 4 behind it for the
//                           MAC-I.
//   add_tunnel()            also false if the peer's address is not of the local one's family
//   receive()               takes up to 32 datagrams. 0 may mean that all of them were answered or
//                           dropped, not that the socket is empty: fd() must be in a
//                           level-triggered epoll. With EPOLLET, or in a loop that ends at 0,
//                           datagrams stay in the socket.
//   tick()                  once a second or more often
//   sink                    hears of an Error Indication once per tunnel, and of a path failure
//                           once per Echo Request. It may call remove_tunnel(), nothing else.
Result<std::unique_ptr<IN3Port>> make_n3_port(const N3Config& config, BufferPool& packets,
                                              BufferPool& large_packets, IN3Sink& sink,
                                              const N3Options& options = {});

}  // namespace gstack::ran
