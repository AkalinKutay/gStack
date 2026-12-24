#pragma once

#include "common/buffer/spsc_ring.h"
#include "ran/api/l2.h"
#include "ran/api/types.h"
#include "ran/api/up.h"

// Rings between ran-slot, ran-up and ran-cp (ran-protocols.md 10.2). If try_push fails, the right
// to the BufferRef stays with the producer.
//   Bearers: the producer keeps DL data back and drops UL data; it never drops a barrier.
//   dl_srb, commands and events: a full ring is an error of the design (fatal).
// ran-cp and ran-up sleep in epoll and are woken by whoever writes to them (11). ran-slot empties
// its rings in the tick and is not woken; only while the cell is stopped does ran-cp wake it after
// every l2_cmd.
//
// There is no order between two rings. An event may depend on what its UE sent before, as an
// RRCReestablishmentRequest does on the last SRB messages. So ran-cp takes an event off l2_evt,
// empties ul_srb, and only then handles the event: what ran-slot wrote to ul_srb first is visible
// by then. Nothing in ul_srb depends on an earlier event.
namespace gstack::ran {

using DlSduRing = SpscRing<RlcSdu, 8192>;         // dl_sdu: ran-up -> ran-slot
using DlSrbRing = SpscRing<RlcSdu, 512>;          // dl_srb: ran-cp -> ran-slot
using UlSduRing = SpscRing<RlcRxSdu, 8192>;       // ul_sdu: ran-slot -> ran-up
using UlSrbRing = SpscRing<RlcRxSdu, 512>;        // ul_srb: ran-slot -> ran-cp
using RlcStatusRing = SpscRing<RlcStatus, 4096>;  // rlc_status: ran-slot -> ran-up
using L2CommandRing = SpscRing<L2Command, 256>;   // l2_cmd: ran-cp -> ran-slot
using L2EventRing = SpscRing<L2Event, 1024>;      // l2_evt: ran-slot -> ran-cp
using UpCommandRing = SpscRing<UpCommand, 256>;   // up_cmd: ran-cp -> ran-up
using UpEventRing = SpscRing<UpEvent, 1024>;      // up_evt: ran-up -> ran-cp

}  // namespace gstack::ran
