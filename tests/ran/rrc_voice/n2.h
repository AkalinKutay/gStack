#pragma once

#include <cstdint>
#include <utility>
#include <vector>

#include "tests/ran/ngap_proc/support.h"

// Values of NGAP messages about calls, put together by hand after TS 38.413 V17.15.0 9.4 like those
// in ../ngap_proc/wire.h. vectors_test.cpp compares them with messages of pycrate.
namespace gstack::ran::rrc::test {

struct N2Flow {
  unsigned qfi = 0, five_qi = 0;
  // With a GBR flow; MFBR is the double.
  uint64_t gfbr_dl = 0, gfbr_ul = 0;
  bool notification_control = false;
  unsigned arp = 8;
  bool can_preempt = false, preemptable = false;
};
// EVS 24.4 with RTCP (ims.md 3.3)
inline constexpr N2Flow kVoiceFlow{.qfi = 2, .five_qi = 1, .gfbr_dl = 44'100, .gfbr_ul = 44'100};

// protect: Security Indication with both kinds of protection required, at the full rate of the UE
ngap::test::Octets setup_transfer(const N2Flow& flow, const ngap::test::Tunnel& upf, bool protect);
ngap::test::Octets modify_transfer(const std::vector<N2Flow>& add_or_modify,
                                   const std::vector<unsigned>& release);
// PDUSessionResourceNotifyTransfer; notify: {QFI, whether it is fulfilled}; preempted: the QFIs
// that the gNB has released for a flow of higher priority
ngap::test::Octets notify_transfer(const std::vector<std::pair<unsigned, bool>>& notify,
                                   const std::vector<unsigned>& preempted = {});

}  // namespace gstack::ran::rrc::test
