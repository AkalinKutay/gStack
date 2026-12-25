// What a call wants besides its bearers: notification control of the GBR flows (2.4.1), DRX
// (2.11), and the connection that stays although nobody speaks (6.4).

#include <algorithm>
#include <tuple>
#include <utility>

#include "ran/rrc/ue/common.h"
#include "ran/rrc/ue/rrc.h"
#include "ran/rrc/ue/voice_drx.h"

namespace gstack::ran::rrc {
namespace {

// Every change is an RRCReconfiguration, so short gaps in the data do not count.
constexpr uint64_t kSilenceUs = 5'000'000;

// ran-slot and ran-up report "fulfilled" after two whole windows (2.4.1), and a third one may have
// been open when the flow changed.
constexpr uint32_t kVerdictWindows = 3;

bool same_qos(const FlowQos& a, const FlowQos& b) {
  const auto all = [](const FlowQos& qos) {
    return std::tie(qos.five_qi, qos.priority_level, qos.gbr, qos.notification_control,
                    qos.an_pdb_ms, qos.averaging_ms, qos.per_scalar, qos.per_exponent, qos.gfbr_dl,
                    qos.gfbr_ul, qos.mfbr_dl, qos.mfbr_ul);
  };
  return all(a) == all(b);
}

}  // namespace

// --- Notification control -----------------------------------------------------------------------

// ran-slot sees GFBR, delay and the losses of the DL, ran-up those of the UL. Each reports changes
// only, so what they say is kept whether anybody has asked for it or not.
void Rrc::on_gbr_report(Ue& ue, DrbId id, GbrSource source, bool fulfilled) {
  const Drb* const drb = ue.bearers.find_drb(id);
  if (drb == nullptr || !drb->qos.gbr) return;
  GbrWatch& watch = ue.gbr[id];
  const auto bit = static_cast<uint8_t>(source);
  watch.faults = static_cast<uint8_t>(fulfilled ? watch.faults & ~bit : watch.faults | bit);
  if (!fulfilled) watch.verdict.stop();  // this one is about the flow as it is now
  if (!watch.verdict.running()) notify_gbr(ue, *drb, watch);
}

// The flow is fulfilled if both say so.
void Rrc::notify_gbr(Ue& ue, const Drb& drb, GbrWatch& watch) {
  const bool fulfilled = watch.faults == 0;
  if (fulfilled == watch.fulfilled || !drb.qos.notification_control || drb.flows.empty() ||
      ue.given_up) {
    return;
  }
  watch.fulfilled = fulfilled;
  SessionNotify notify{.ue = ue.key,
                       .id = drb.config.session,
                       .flows = {},
                       .released = {},
                       .session_released = std::nullopt};
  for (const QosFlowSetup& flow : drb.flows) notify.flows.emplace_back(flow.qfi, fulfilled);
  ports_.ngap.session_notify(notify);
}

void Rrc::restart_gbr_watches(Ue& ue, const Bearers& next) {
  for (const Drb& drb : next.drbs) {
    if (!drb.qos.gbr || drb.flows.empty()) continue;
    const uint32_t verdict_ms = kVerdictWindows * drb.qos.averaging_ms;
    if (const Drb* const same = ue.bearers.find_drb(drb.config.id)) {
      const auto watch = ue.gbr.find(drb.config.id);
      if (watch == ue.gbr.end() || same_qos(same->qos, drb.qos)) continue;
      // TS 23.501 V17.15.0 5.7.2.4.1a NOTE 3: the core takes the new parameters for fulfilled.
      watch->second.fulfilled = true;
      watch->second.verdict.start(verdict_ms);
      continue;
    }
    // A DRB that takes the place of another one (6.8.6): the threads start with "fulfilled", but
    // the core has heard something else.
    const Drb* const old = ue.bearers.find_flow(drb.config.session, drb.flows.front().qfi);
    if (old == nullptr) continue;
    const auto watch = ue.gbr.find(old->config.id);
    if (watch == ue.gbr.end() || watch->second.fulfilled) continue;
    GbrWatch& carried = ue.gbr[drb.config.id];
    carried.fulfilled = false;
    carried.verdict.start(verdict_ms);
  }
}

void Rrc::check_gbr_watches(Ue& ue) {
  for (auto& [id, watch] : ue.gbr) {
    if (!watch.verdict.expired(now_us_)) continue;
    if (const Drb* const drb = ue.bearers.find_drb(id)) notify_gbr(ue, *drb, watch);
  }
}

// --- Activity -----------------------------------------------------------------------------------

void Rrc::on_activity(Ue& ue, const UpEvent::Activity& activity) {
  if ((activity.active_drbs & data_drbs(ue.bearers)) != 0) ue.last_data_us = now_us_;
  // The GBR flows of a call may be silent (6.4).
  const uint64_t limit_us = uint64_t{1000} * config_.inactivity_timer_ms;
  if (activity.idle_ms >= config_.inactivity_timer_ms && ue.state == UeState::Active &&
      !ue.given_up && ue.tasks.empty() && !ue.bearers.has_gbr() &&
      now_us_ - ue.last_signalling_us >= limit_us) {
    request_release(ue, radio_cause(RadioNetworkCause::UserInactivity));
  }
}

// --- DRX ----------------------------------------------------------------------------------------

bool Rrc::wants_drx(const Ue& ue, const Bearers& bearers) const {
  return options_.drx && ue.capabilities && ue.capabilities->long_drx && is_voice_call(bearers) &&
         now_us_ - ue.last_data_us >= kSilenceUs;
}

Rrc::Outcome Rrc::start(Ue& ue, DrxChange& task) {
  return reconfigure(ue, {.task = task, .results = {}, .released = {}, .change = {}},
                     {.bearers = ue.bearers, .nas = {}});
}

}  // namespace gstack::ran::rrc
