#include "ran/up/drb.h"

#include <optional>
#include <utility>

namespace gstack::ran::up {
namespace {

// A UE can make every PDU fail; ran-cp hears of one a second.
constexpr uint64_t kFailureReportUs = 1'000'000;

}  // namespace

bool Drb::open(const DrbPorts& ports, size_t place, const Identity& id,
               const UpCommand::DrbConfig& config) noexcept {
  const BearerId bearer{.ue = id.ue, .lcid = drb_lcid(id.drb), .epoch = config.epoch};
  pdcp_ = ports.pdcp.open(bearer, config.pdcp, config.sec, *this);
  if (pdcp_.tx == nullptr) {
    return false;
  }
  ports_ = &ports;
  id_ = id;
  place_ = place;
  epochs_.open(config.epoch);
  integrity_ = config.sec.integrity;
  last_data_us_ = ports.now_us;
  next_failure_report_us_ = 0;
  ul_per_.open(config.ul_per, config.pdcp.rlc_am, config.epoch, ports.now_us);
  sdap_ = config.sdap;
  replaces_ = 0;
  return true;
}

void Drb::close() noexcept {
  ports_->pdcp.close(pdcp_);
  pdcp_ = {};
}

void Drb::reconfigure(const UpCommand::DrbConfig& config) noexcept {
  pdcp_.tx->reconfigure(config.pdcp);
  pdcp_.rx->reconfigure(config.pdcp);
  ul_per_.reconfigure(config.ul_per, ports_->now_us);
  sdap_ = config.sdap;
}

void Drb::reestablish(const UpCommand::Reestablish& command) noexcept {
  epochs_.await(command.epoch);
  pdcp_.tx->reestablish(command.epoch, command.sec);
  pdcp_.rx->reestablish(command.epoch, command.sec);
}

void Drb::on_status(const RlcStatus& status) noexcept {
  const bool barrier = status.type == RlcStatus::Type::Barrier;
  if (barrier) {
    epochs_.pass(Direction::Dl, status.bearer.epoch);
  }
  pdcp_.tx->on_status(status);
  if (barrier) {
    report_applied();
  }
}

size_t Drb::on_uplink(const RlcRxSdu& sdu) noexcept {
  if (sdu.barrier) {
    epochs_.pass(Direction::Ul, sdu.bearer.epoch);
  }
  delivered_ = 0;
  pdcp_.rx->on_sdu(sdu);
  report_applied();
  return delivered_;
}

void Drb::on_downlink(BufferPtr sdu) noexcept {
  last_data_us_ = ports_->now_us;
  pdcp_.tx->on_sdu(std::move(sdu), static_cast<uint32_t>(ports_->now_us));
}

size_t Drb::tick() noexcept {
  delivered_ = 0;
  pdcp_.rx->tick(ports_->now_us);
  report_applied();
  switch (ul_per_.tick(ports_->now_us)) {
    case UlPerMonitor::Change::None:
      break;
    case UlPerMonitor::Change::NotFulfilled:
      ports_->events.write(event(UpEvent::Type::UlPerNotFulfilled));
      break;
    case UlPerMonitor::Change::Fulfilled:
      ports_->events.write(event(UpEvent::Type::UlPerFulfilled));
      break;
  }
  return delivered_;
}

// PDCP is asked, not told: a UM receiver enters the epoch only when all SDUs from before the
// barrier are delivered, which can take it more than one call.
void Drb::report_applied() noexcept {
  if (!epochs_.awaits_barrier()) {
    return;
  }
  if (const std::optional<uint16_t> epoch =
          epochs_.finish(pdcp_.tx->active_epoch(), pdcp_.rx->active_epoch())) {
    UpEvent applied = event(UpEvent::Type::Applied);
    applied.epoch = *epoch;
    ports_->events.write(applied);
  }
}

UpEvent Drb::event(UpEvent::Type type) const noexcept {
  UpEvent event{};
  event.type = type;
  event.ue = id_.ue;
  event.session = id_.session;
  event.drb = id_.drb;
  return event;
}

// --- IDrbSink ------------------------------------------------------------------------------------

void Drb::on_drb_sdu(const BearerId& bearer, uint32_t count, BufferPtr sdu) noexcept {
  ++delivered_;
  ul_per_.on_sdu(bearer.epoch, count);
  if (const std::optional<Qfi> qfi = ports_->sdap.map_ul(id_.ue, id_.session, id_.drb, sdu)) {
    last_data_us_ = ports_->now_us;
    ports_->uplink.push(place_, *qfi, std::move(sdu));
  }
}

void Drb::on_drb_integrity_failure(const BearerId& /*bearer*/, uint32_t count) noexcept {
  if (ports_->now_us < next_failure_report_us_) {
    return;
  }
  next_failure_report_us_ = ports_->now_us + kFailureReportUs;
  UpEvent failure = event(UpEvent::Type::IntegrityFailure);
  failure.count = count;
  ports_->events.offer(failure);
}

void Drb::on_count_threshold(const BearerId& /*bearer*/, uint32_t count) noexcept {
  UpEvent threshold = event(UpEvent::Type::CountThreshold);
  threshold.count = count;
  ports_->events.write(threshold);
}

}  // namespace gstack::ran::up
