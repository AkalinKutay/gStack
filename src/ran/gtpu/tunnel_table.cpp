#include "ran/gtpu/tunnel_table.h"

#include "common/types.h"
#include "ran/gtpu/socket_address.h"

namespace gstack::ran::n3 {

TunnelTable::TunnelTable(size_t capacity) : entries_(capacity) {
  GSTACK_ASSERT(capacity < kNone);
  buckets_.fill(kNone);
  by_session_.fill(kNone);
  for (size_t i = capacity; i-- > 0;) {
    entries_[i].next = free_;
    free_ = static_cast<uint16_t>(i);
  }
}

void TunnelTable::add(const Tunnel& tunnel) noexcept {
  GSTACK_ASSERT(!full() && static_cast<size_t>(tunnel.ue.index) < kMaxUe);
  uint16_t& by_session = by_session_[session_slot(tunnel.ue, tunnel.session)];
  GSTACK_ASSERT(by_session == kNone && "the last tunnel of the session was not removed");
  GSTACK_ASSERT(find_dl(tunnel.dl_teid).tunnel == nullptr && "the DL TEID is in use");

  const uint16_t at = free_;
  Entry& entry = entries_[at];
  free_ = entry.next;
  uint16_t& bucket = buckets_[bucket_of(tunnel.dl_teid)];
  entry = {.tunnel = tunnel, .next = bucket, .used = true};
  bucket = at;
  by_session = at;
}

void TunnelTable::remove(const Tunnel& tunnel) noexcept {
  uint16_t& by_session = by_session_[session_slot(tunnel.ue, tunnel.session)];
  const uint16_t at = by_session;
  GSTACK_ASSERT(at != kNone && &entries_[at].tunnel == &tunnel);
  by_session = kNone;

  Entry& entry = entries_[at];
  uint16_t* link = &buckets_[bucket_of(tunnel.dl_teid)];
  while (*link != at) {
    link = &entries_[*link].next;
  }
  *link = entry.next;
  entry.next = free_;
  entry.used = false;
  free_ = at;
}

Tunnel* TunnelTable::find(UeKey ue, PduSessionId session) noexcept {
  if (static_cast<size_t>(ue.index) >= kMaxUe) {
    return nullptr;
  }
  const uint16_t at = by_session_[session_slot(ue, session)];
  return at != kNone && entries_[at].tunnel.ue == ue ? &entries_[at].tunnel : nullptr;
}

TunnelTable::DlMatch TunnelTable::find_dl(uint32_t teid) const noexcept {
  DlMatch match{.tunnel = nullptr, .old_generation = false};
  for (uint16_t at = buckets_[bucket_of(teid)]; at != kNone; at = entries_[at].next) {
    const Tunnel& tunnel = entries_[at].tunnel;
    if (tunnel.dl_teid == teid) {
      return {.tunnel = &tunnel, .old_generation = false};
    }
    match.old_generation |= ((tunnel.dl_teid ^ teid) & kTeidIndexMask) == 0;
  }
  return match;
}

Tunnel* TunnelTable::find_ul(const IpAddress& upf, uint32_t teid) noexcept {
  for (Entry& entry : entries_) {
    if (entry.used && entry.tunnel.ul.teid == teid && same_address(entry.tunnel.ul.peer, upf)) {
      return &entry.tunnel;
    }
  }
  return nullptr;
}

}  // namespace gstack::ran::n3
