#include "tests/ran/rrc_voice/n2.h"

namespace gstack::ran::rrc::test {
namespace {

using namespace ngap::test;

void put_rate(Per& out, uint64_t bits_per_s) {
  out.bits(0, 1);
  put_integer(out, bits_per_s, 3);
}

// QosFlowLevelQosParameters with a NonDynamic5QIDescriptor
void put_parameters(Per& out, const N2Flow& flow) {
  const bool gbr = flow.gfbr_dl != 0 || flow.gfbr_ul != 0;
  out.bits(0, 1).bits(gbr, 1).bits(0, 3);
  out.bits(0, 2).bits(0, 5).bits(0, 1).number(flow.five_qi, 1);
  out.bits(0, 2).bits(flow.arp - 1, 4);
  out.bits(0, 1).bits(flow.can_preempt, 1).bits(0, 1).bits(flow.preemptable, 1);
  if (!gbr) return;
  out.bits(0, 1).bits(flow.notification_control, 1).bits(0, 3);
  put_rate(out, 2 * flow.gfbr_dl);
  put_rate(out, 2 * flow.gfbr_ul);
  put_rate(out, flow.gfbr_dl);
  put_rate(out, flow.gfbr_ul);
  if (flow.notification_control) out.bits(0, 1);
}

}  // namespace

Octets setup_transfer(const N2Flow& flow, const Tunnel& upf, bool protect) {
  Per tunnel, flows;
  put(tunnel, upf);
  flows.bits(0, 6).bits(0, 3);
  put_qfi(flows, flow.qfi);
  put_parameters(flows, flow);
  std::vector<Ie> ies{{130, kReject, ambr(100'000'000, 50'000'000)},
                      {139, kReject, tunnel.done()},
                      {134, kReject, enumerated(0, 3)}};  // ipv4
  if (protect) {
    ies.push_back({138, kReject, Per().bits(0b010, 3).bits(0, 3).bits(0, 3).bits(1, 2).done()});
  }
  ies.push_back({136, kReject, flows.done()});
  return container(ies);
}

Octets modify_transfer(const std::vector<N2Flow>& add_or_modify,
                       const std::vector<unsigned>& release) {
  std::vector<Ie> ies;
  if (!add_or_modify.empty()) {
    Per flows;
    flows.bits(add_or_modify.size() - 1, 6);
    for (const N2Flow& flow : add_or_modify) {
      flows.bits(0b0100, 4);
      put_qfi(flows, flow.qfi);
      put_parameters(flows, flow);
    }
    ies.push_back({135, kReject, flows.done()});
  }
  if (!release.empty()) {
    std::vector<FailedFlow> flows;
    flows.reserve(release.size());
    for (const unsigned qfi : release) flows.push_back({qfi, kNasNormalRelease});
    Per list;
    put(list, flows);
    ies.push_back({137, kReject, list.done()});
  }
  return container(ies);
}

Octets notify_transfer(const std::vector<std::pair<unsigned, bool>>& notify,
                       const std::vector<unsigned>& preempted) {
  Per out;
  out.bits(0, 1).bits(!notify.empty(), 1).bits(!preempted.empty(), 1).bits(0, 1);
  if (!notify.empty()) {
    out.bits(notify.size() - 1, 6);
    for (const auto& [qfi, fulfilled] : notify) {
      out.bits(0, 2);
      put_qfi(out, qfi);
      out.bits(0, 1).bits(fulfilled ? 0 : 1, 1);
    }
  }
  if (!preempted.empty()) {
    out.bits(preempted.size() - 1, 6);
    for (const unsigned qfi : preempted) {
      out.bits(0, 2);
      put_qfi(out, qfi);
      // radioNetwork, release-due-to-pre-emption: the second value behind the extension marker,
      // a normally small number (X.691 11.6)
      out.bits(0, 3).bits(1, 1).bits(0, 1).bits(1, 6);
    }
  }
  return out.done();
}

}  // namespace gstack::ran::rrc::test
