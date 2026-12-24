#include "tests/core/fakes/fake_upf.h"

#include <algorithm>
#include <utility>

namespace gstack::core::fakes {
namespace {

constexpr Ipv4 kN3Address{0x7F000001};

template <class T>
const T* find_id(const std::vector<T>& items, uint16_t id) {
  const auto it = std::find_if(items.begin(), items.end(), [&](const T& i) { return i.id == id; });
  return it == items.end() ? nullptr : &*it;
}

template <class T>
void put(std::vector<T>& items, const T& item) {
  const auto it =
      std::find_if(items.begin(), items.end(), [&](const T& i) { return i.id == item.id; });
  if (it == items.end()) {
    items.push_back(item);
  } else {
    *it = item;
  }
}

template <class T>
void remove_id(std::vector<T>& items, uint16_t id) {
  GSTACK_ASSERT(find_id(items, id) != nullptr && "removal of an unknown rule");
  std::erase_if(items, [&](const T& item) { return item.id == id; });
}

template <class T>
bool unique_ids(const std::vector<T>& items) {
  return std::all_of(items.begin(), items.end(),
                     [&](const T& item) { return find_id(items, item.id) == &item; });
}

bool matches(const SdfFilter& filter, Direction direction, const FakeUserPlane::Packet& packet) {
  const bool ip = filter.remote_ip.addr == 0 || filter.remote_ip == packet.remote_ip;
  const bool protocol = filter.protocol == 0 || filter.protocol == packet.protocol;
  const bool port = direction == Direction::ul
                        ? filter.remote_port == 0 || filter.remote_port == packet.remote_port
                        : filter.local_port == 0 || filter.local_port == packet.local_port;
  return ip && protocol && port;
}

// The matching PDR with the lowest precedence value; null: drop (core-network.md 6.4).
const Pdr* classify(const SessionRules& rules, Direction direction,
                    const FakeUserPlane::Packet& packet) {
  const Pdr* best = nullptr;
  for (const Pdr& pdr : rules.pdrs) {
    if (pdr.direction == direction && matches(pdr.filter, direction, packet) &&
        (best == nullptr || pdr.precedence < best->precedence)) {
      best = &pdr;
    }
  }
  return best;
}

bool gate_open(const SessionRules& rules, const Pdr& pdr) {
  const Qer* qer = find_id(rules.qers, pdr.qer_id);
  GSTACK_ASSERT(qer != nullptr && "check_rules has accepted the rules");
  return pdr.direction == Direction::ul ? qer->ul_open : qer->dl_open;
}

}  // namespace

FakeUserPlane::Session& FakeUserPlane::session(UpSessionId id) {
  const auto it = sessions_.find(id.value);
  GSTACK_ASSERT(it != sessions_.end() && "unknown user plane session");
  return it->second;
}

const FakeUserPlane::Session& FakeUserPlane::session(UpSessionId id) const {
  const auto it = sessions_.find(id.value);
  GSTACK_ASSERT(it != sessions_.end() && "unknown user plane session");
  return it->second;
}

const SessionRules& FakeUserPlane::rules(UpSessionId id) const { return session(id).rules; }
GtpTunnel FakeUserPlane::cn_tunnel(UpSessionId id) const { return session(id).cn; }
size_t FakeUserPlane::buffered(UpSessionId id) const { return session(id).buffer.size(); }
UsageCounters FakeUserPlane::usage(UpSessionId id) const { return session(id).usage; }

void FakeUserPlane::check_rules(const SessionRules& rules, std::optional<UpSessionId> own) const {
  GSTACK_ASSERT(rules.ue_ip.addr != 0 && "a session without a UE address");
  for (const auto& [id, other] : sessions_) {
    const bool same = other.rules.dnn_index == rules.dnn_index && other.rules.ue_ip == rules.ue_ip;
    GSTACK_ASSERT((!same || (own && own->value == id)) && "two sessions with one UE address");
  }
  GSTACK_ASSERT(find_id(rules.qers, 0) == nullptr && "0 is not a QER id");
  GSTACK_ASSERT(unique_ids(rules.pdrs) && unique_ids(rules.qers) && "a rule id is not unique");
  for (const Pdr& pdr : rules.pdrs) {
    GSTACK_ASSERT(pdr.qfi >= 1 && pdr.qfi <= 63 && "QFI");
    GSTACK_ASSERT(find_id(rules.qers, pdr.qer_id) != nullptr && "a PDR refers to an unknown QER");
  }
  const bool has_tunnel = rules.dl.gnb.address.addr != 0;
  GSTACK_ASSERT(has_tunnel == (rules.dl.action == DlAction::forward) &&
                "the gNB tunnel belongs to forward and only to forward");
}

Result<UpSessionInfo> FakeUserPlane::establish(const SessionRules& rules) {
  core_.record("UserPlane.establish");
  establish_calls.push_back(rules);
  if (std::optional<Error> fault = establish_faults.next()) {
    return *std::move(fault);
  }
  check_rules(rules, std::nullopt);
  if (sessions_.size() >= max_sessions) {
    return Error{Errc::no_resource, "no session left"};
  }
  const UpSessionId id{next_id_++};
  const GtpTunnel cn{kN3Address, next_teid_++};
  sessions_.emplace(id.value, Session{rules, cn, {}, {}});
  return UpSessionInfo{id, cn};
}

Result<UpSessionInfo> FakeUserPlane::modify(UpSessionId id, const RuleUpdate& update) {
  core_.record("UserPlane.modify");
  modify_calls.push_back({id, update});
  Session& s = session(id);
  if (std::optional<Error> fault = modify_faults.next()) {
    return *std::move(fault);
  }
  SessionRules rules = s.rules;
  for (const uint16_t pdr : update.remove_pdrs) {
    remove_id(rules.pdrs, pdr);
  }
  for (const uint16_t qer : update.remove_qers) {
    remove_id(rules.qers, qer);
  }
  for (const Qer& qer : update.put_qers) {
    put(rules.qers, qer);
  }
  for (const Pdr& pdr : update.put_pdrs) {
    put(rules.pdrs, pdr);
  }
  rules.session_ambr = update.session_ambr.value_or(rules.session_ambr);
  rules.dl = update.dl.value_or(rules.dl);
  check_rules(rules, id);
  s.rules = std::move(rules);

  if (update.new_ul_teid) {
    s.cn.teid = next_teid_++;
  }
  if (update.drop_buffer || s.rules.dl.action == DlAction::drop) {
    s.usage.dropped += s.buffer.size();
    s.buffer.clear();
  }
  if (s.rules.dl.action == DlAction::forward) {
    for (const Waiting& waiting : std::exchange(s.buffer, {})) {
      deliver(id, s, waiting);
    }
  }
  return UpSessionInfo{id, s.cn};
}

void FakeUserPlane::release(UpSessionId id) {
  core_.record("UserPlane.release");
  release_calls.push_back(id);
  const size_t erased = sessions_.erase(id.value);
  GSTACK_ASSERT(erased == 1 && "unknown user plane session");
}

void FakeUserPlane::deliver(UpSessionId id, Session& s, const Waiting& waiting) {
  ++s.usage.dl_packets;
  s.usage.dl_bytes += waiting.packet.size;
  delivered.push_back({id, waiting.qfi, s.rules.dl.gnb, waiting.packet});
}

FakeUserPlane::Verdict FakeUserPlane::downlink(UpSessionId id, const Packet& packet) {
  Session& s = session(id);
  const Pdr* pdr = classify(s.rules, Direction::dl, packet);
  if (pdr == nullptr || !gate_open(s.rules, *pdr) || s.rules.dl.action == DlAction::drop) {
    ++s.usage.dropped;
    return Verdict::dropped;
  }
  const Waiting waiting{pdr->qfi, packet};
  if (s.rules.dl.action == DlAction::forward) {
    deliver(id, s, waiting);
    return Verdict::passed;
  }
  s.buffer.push_back(waiting);
  if (s.buffer.size() == 1) {
    core_.post([this, id, qfi = waiting.qfi] {
      if (sink_ != nullptr) {
        sink_->on_downlink_data(id, qfi);
      }
    });
  }
  return Verdict::buffered;
}

FakeUserPlane::Verdict FakeUserPlane::uplink(UpSessionId id, Qfi qfi, const Packet& packet) {
  Session& s = session(id);
  const Pdr* pdr = classify(s.rules, Direction::ul, packet);
  if (pdr == nullptr || pdr->qfi != qfi || !gate_open(s.rules, *pdr)) {
    ++s.usage.dropped;
    return Verdict::dropped;
  }
  ++s.usage.ul_packets;
  s.usage.ul_bytes += packet.size;
  return Verdict::passed;
}

void FakeUserPlane::receive_error_indication(UpSessionId id) {
  core_.post([this, id] {
    if (sink_ != nullptr) {
      sink_->on_error_indication(id);
    }
  });
}

void FakeUpReportSink::on_downlink_data(UpSessionId id, Qfi qfi) {
  core_.record_event("UpReportSink.on_downlink_data");
  downlink_data.push_back({id, qfi});
}

void FakeUpReportSink::on_error_indication(UpSessionId id) {
  core_.record_event("UpReportSink.on_error_indication");
  error_indications.push_back(id);
}

}  // namespace gstack::core::fakes
