#include "ran/sdap/sdap.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "common/metrics/metrics.h"
#include "common/types.h"

namespace gstack::ran {
namespace {

constexpr size_t kFlows = 64;       // QFI, TS 37.324 6.3.4
constexpr size_t kDrbIds = 32 + 1;  // DRB-Identity is 1 to 32 (TS 38.331 V17.18.0 6.3.2)
constexpr uint8_t kDataPdu = 0x80;  // D/C, figures 6.2.2.3-1 and 6.2.3-1
constexpr uint8_t kQfiMask = 0x3F;  // both directions; the reserved bit of UL is ignored (6.3.5)
constexpr uint32_t kHeaderBytes = 1;

struct Counters {
  // sdap_rx_dropped{...}
  metrics::Counter& qfi = metrics::counter("sdap_rx_dropped", "qfi");  // not on this DRB
  metrics::Counter& no_drb = metrics::counter("sdap_rx_dropped", "no_drb");
  metrics::Counter& malformed = metrics::counter("sdap_rx_dropped", "malformed");  // no data

  metrics::Counter& end_markers = metrics::counter("sdap_rx_end_markers");
};

// A BufferPtr shows its bytes only, not where they lie in the block.
BufferRef window_of(BufferPtr& buffer) noexcept {
  const BufferRef window = buffer.release();
  buffer = BufferPtr::adopt(window);
  return window;
}

class Sdap final : public ISdap {
 public:
  void set_drb(UeKey key, PduSessionId id, DrbId drb, const SdapConfig& config) noexcept override {
    GSTACK_ASSERT(static_cast<size_t>(key.index) < kMaxUe && drb >= 1 && drb < kDrbIds);
    GSTACK_ASSERT((config.ul_header || std::has_single_bit(config.qfi_mask)) &&
                  "without the UL header a DRB has exactly one flow");
    GSTACK_ASSERT((!config.default_drb || config.ul_header) &&
                  "the default DRB has the UL header (TS 38.331 6.3.2, sdap-HeaderUL)");
    Ue& ue = ues_[static_cast<size_t>(key.index)];
    GSTACK_ASSERT((ue.sessions.empty() || ue.key == key) &&
                  "the last UE with this index was not removed");
    Drb& entry = ue.drbs[drb];
    GSTACK_ASSERT((!entry.open || (entry.session == id && same_headers(entry.config, config))) &&
                  "the session and the headers of a DRB do not change");

    ue.key = key;
    entry = {.open = true, .session = id, .config = config};
    Session* session = find_session(ue, id);
    if (session == nullptr) {
      ue.sessions.push_back({.id = id, .default_drb = 0, .drb_of = {}});
      session = ue.sessions.end() - 1;
    }
    forget(*session, drb);
    for (size_t qfi = 0; qfi < kFlows; ++qfi) {
      if (carries(config, qfi)) {
        session->drb_of[qfi] = drb;
      }
    }
    if (config.default_drb) {
      session->default_drb = drb;
    }
  }

  void remove_drb(UeKey key, PduSessionId id, DrbId drb) noexcept override {
    Ue* const ue = find_ue(key);
    if (ue == nullptr || find_drb(*ue, id, drb) == nullptr) {
      return;
    }
    ue->drbs[drb].open = false;
    Session* const session = find_session(*ue, id);
    forget(*session, drb);
    if (std::none_of(ue->drbs.begin(), ue->drbs.end(),
                     [id](const Drb& other) { return other.open && other.session == id; })) {
      ue->sessions.erase_unordered(static_cast<size_t>(session - ue->sessions.begin()));
    }
  }

  DrbId map_dl(UeKey key, PduSessionId id, Qfi qfi, BufferPtr& sdu) noexcept override {
    GSTACK_ASSERT(qfi < kFlows);
    Ue* const ue = find_ue(key);
    const Session* const session = ue != nullptr ? find_session(*ue, id) : nullptr;
    if (session == nullptr) {
      return 0;
    }
    const DrbId drb = session->drb_of[qfi] != 0 ? session->drb_of[qfi] : session->default_drb;
    if (drb != 0 && ue->drbs[drb].config.dl_header) {
      // Figure 6.2.2.2-1. RDI and RQI stay 0: no reflective mapping (ran-protocols.md 5).
      const BufferRef window = window_of(sdu);
      sdu.set_window(window.offset - kHeaderBytes, window.len + kHeaderBytes);
      sdu.bytes()[0] = qfi;
    }
    return drb;
  }

  std::optional<Qfi> map_ul(UeKey key, PduSessionId id, DrbId drb,
                            BufferPtr& sdu) noexcept override {
    Ue* const ue = find_ue(key);
    const Drb* const entry = ue != nullptr ? find_drb(*ue, id, drb) : nullptr;
    if (entry == nullptr) {
      counters_.no_drb.add();
      return std::nullopt;
    }
    const SdapConfig& config = entry->config;
    const std::span<const uint8_t> pdu = sdu.bytes();
    if (config.ul_header && !pdu.empty() && (pdu[0] & kDataPdu) == 0) {
      // The UE maps the flow to this DRB no longer (6.1.2). It may name a flow that is not in the
      // mask: without a rule of its own the flow was on the default DRB (5.3.1).
      counters_.end_markers.add();
      return std::nullopt;
    }
    const uint32_t header = config.ul_header ? kHeaderBytes : 0;
    if (pdu.size() <= header) {
      counters_.malformed.add();
      return std::nullopt;
    }
    if (!config.ul_header) {
      return static_cast<Qfi>(std::countr_zero(config.qfi_mask));
    }
    const auto qfi = static_cast<Qfi>(pdu[0] & kQfiMask);
    if (!carries(config, qfi)) {
      counters_.qfi.add();
      return std::nullopt;
    }
    const BufferRef window = window_of(sdu);
    sdu.set_window(window.offset + kHeaderBytes, window.len - kHeaderBytes);
    return qfi;
  }

 private:
  struct Drb {
    bool open;
    PduSessionId session;
    SdapConfig config;
  };
  struct Session {  // has a DRB
    PduSessionId id;
    DrbId default_drb;                 // 0: none
    std::array<DrbId, kFlows> drb_of;  // by QFI; 0: the default DRB
  };
  struct Ue {
    UeKey key;
    StaticVector<Session, kMaxDrb> sessions;
    std::array<Drb, kDrbIds> drbs;
  };

  static bool carries(const SdapConfig& config, size_t qfi) noexcept {
    return (config.qfi_mask >> qfi & 1) != 0;
  }
  static bool same_headers(const SdapConfig& a, const SdapConfig& b) noexcept {
    return a.ul_header == b.ul_header && a.dl_header == b.dl_header;
  }

  Ue* find_ue(UeKey key) noexcept {
    const auto index = static_cast<size_t>(key.index);
    return index < kMaxUe && ues_[index].key == key ? &ues_[index] : nullptr;
  }
  static Session* find_session(Ue& ue, PduSessionId id) noexcept {
    Session* const session = std::find_if(ue.sessions.begin(), ue.sessions.end(),
                                          [id](const Session& s) { return s.id == id; });
    return session != ue.sessions.end() ? session : nullptr;
  }
  static const Drb* find_drb(const Ue& ue, PduSessionId id, DrbId drb) noexcept {
    return drb < kDrbIds && ue.drbs[drb].open && ue.drbs[drb].session == id ? &ue.drbs[drb]
                                                                            : nullptr;
  }
  // Leaves the DL flows of the DRB to the default DRB.
  static void forget(Session& session, DrbId drb) noexcept {
    std::replace(session.drb_of.begin(), session.drb_of.end(), drb, DrbId{0});
    if (session.default_drb == drb) {
      session.default_drb = 0;
    }
  }

  std::array<Ue, kMaxUe> ues_{};
  Counters counters_;
};

}  // namespace

std::unique_ptr<ISdap> make_sdap() { return std::make_unique<Sdap>(); }

}  // namespace gstack::ran
