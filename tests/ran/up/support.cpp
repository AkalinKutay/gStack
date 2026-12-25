#include "tests/ran/up/support.h"

#include <algorithm>
#include <utility>

namespace gstack::ran::test {
namespace {

std::unique_ptr<FdNotifier> make_notifier() {
  auto notifier = FdNotifier::create();
  GSTACK_ASSERT(static_cast<bool>(notifier));
  return std::move(notifier).value();
}

}  // namespace

// --- Commands ------------------------------------------------------------------------------------

GtpTunnel tunnel_to_upf(uint32_t teid) { return {.peer = ip(kUpf), .teid = teid}; }

UpCommand command(UpCommand::Type type, UeKey ue, PduSessionId session, DrbId drb) {
  UpCommand command{};
  command.type = type;
  command.ue = ue;
  command.session = session;
  command.drb = drb;
  return command;
}

UpCommand add_session(UeKey ue, PduSessionId session, uint32_t teid) {
  UpCommand add = command(UpCommand::Type::AddSession, ue, session);
  add.tunnel = {
      .ul = tunnel_to_upf(teid),
      .dl_teid = uint32_t{ue.generation} << 20 | static_cast<uint32_t>(ue.index) << 8 | session};
  return add;
}

SecurityConfig security(bool integrity, uint32_t seed) {
  SecurityConfig config{};
  config.nea = NeaId::Nea2;
  config.nia = NiaId::Nia2;
  config.cipher = true;
  config.integrity = integrity;
  const Bytes keys = pattern(32, seed);
  std::copy_n(keys.begin(), 16, config.k_enc.begin());
  std::copy_n(keys.begin() + 16, 16, config.k_int.begin());
  return config;
}

UpCommand add_drb(UeKey ue, PduSessionId session, DrbId drb, uint16_t epoch, bool integrity) {
  UpCommand add = command(UpCommand::Type::AddDrb, ue, session, drb);
  add.drb_config = {.epoch = epoch,
                    .pdcp = {.sn_bits = 18,
                             .rlc_am = true,
                             .status_report_required = false,
                             .discard_ms = kInf16,
                             .t_reordering_ms = 80,
                             .rohc_max_cid = 0,
                             .rohc_rtp = false,
                             .rohc_udp = false,
                             .sdap_ul_header = true,
                             .sdap_dl_header = false},
                    .sdap = {.default_drb = false,
                             .ul_header = true,
                             .dl_header = false,
                             .qfi_mask = uint64_t{1} << kQfi},
                    .sec = security(integrity, epoch),
                    .ul_per = {.scalar = 1, .exponent = 2, .averaging_ms = 0}};
  return add;
}

UpCommand reestablish(const UpCommand& add_drb, uint16_t epoch) {
  UpCommand again =
      command(UpCommand::Type::ReestablishDrb, add_drb.ue, add_drb.session, add_drb.drb);
  again.reestablish = {.epoch = epoch, .sec = security(add_drb.drb_config.sec.integrity, epoch)};
  return again;
}

// --- N3 ------------------------------------------------------------------------------------------

FakeN3::FakeN3(IN3Sink& to) : sink(to), ready_(make_notifier()) {}
FakeN3::~FakeN3() = default;

void FakeN3::deliver(UeKey ue, PduSessionId session, Qfi qfi, BufferPtr sdu) {
  arrived.push_back({.ue = ue, .session = session, .qfi = qfi, .sdu = std::move(sdu)});
}

bool FakeN3::add_tunnel(UeKey ue, PduSessionId session, const GtpTunnel& ul,
                        uint32_t /*dl_teid*/) noexcept {
  const rt::RtExemption exempt;
  if (tunnels_.size() == max_tunnels || ul.peer.len != 4) {
    return false;
  }
  const bool added = tunnels_.try_emplace({ue.index, session}, Tunnel{.ue = ue, .ul = ul}).second;
  GSTACK_ASSERT(added && "the last tunnel of the session was not removed");
  return true;
}

void FakeN3::remove_tunnel(UeKey ue, PduSessionId session) noexcept {
  const rt::RtExemption exempt;
  if (has_tunnel(ue, session)) {
    tunnels_.erase({ue.index, session});
  }
}

bool FakeN3::has_tunnel(UeKey ue, PduSessionId session) const {
  const auto it = tunnels_.find({ue.index, session});
  return it != tunnels_.end() && it->second.ue == ue;
}

size_t FakeN3::receive(std::span<GtpRxItem> out) noexcept {
  const rt::RtExemption exempt;
  size_t count = 0;
  while (count < out.size() && !arrived.empty()) {
    if (has_tunnel(arrived.front().ue, arrived.front().session)) {
      GSTACK_ASSERT(!out[count].sdu && "an SDU was left in the batch");
      out[count++] = std::move(arrived.front());
    }
    arrived.pop_front();
  }
  return count;
}

void FakeN3::send(std::span<const GtpTxItem> items) noexcept {
  const rt::RtExemption exempt;
  GSTACK_ASSERT(!items.empty() && items.size() <= 32);
  batches.push_back(items.size());
  if (when_sent) {
    when_sent();
  }
  for (const GtpTxItem& item : items) {
    if (!has_tunnel(item.ue, item.session)) {
      ++no_tunnel;
      continue;
    }
    const std::span<const uint8_t> bytes = item.sdu.bytes();
    sent.push_back({.ue = item.ue,
                    .session = item.session,
                    .qfi = item.qfi,
                    .sdu = {bytes.begin(), bytes.end()},
                    .teid = tunnels_.at({item.ue.index, item.session}).ul.teid});
  }
}

void FakeN3::tick(uint64_t now_us) noexcept {
  const rt::RtExemption exempt;
  ticks.push_back(now_us);
}

// --- PDCP ----------------------------------------------------------------------------------------

void FakePdcp::Tx::on_sdu(BufferPtr sdu, uint32_t arrival_us) noexcept {
  const rt::RtExemption exempt;
  const std::span<const uint8_t> bytes = sdu.bytes();
  entity_.dl.emplace_back(bytes.begin(), bytes.end());
  entity_.arrivals.push_back(arrival_us);
  entity_.backlog += bytes.size();
}

size_t FakePdcp::Tx::pump(uint32_t budget_bytes) noexcept {
  const rt::RtExemption exempt;
  entity_.budgets.push_back(budget_bytes);
  entity_.work_left = false;
  if (entity_.factory.ring.free_slots() == 0) {
    return 0;
  }
  if (entity_.put_off != 0) {
    entity_.work_left = true;
    --entity_.put_off;
    entity_.when_put_off(entity_);
    return 0;
  }
  size_t written = std::min<size_t>(entity_.backlog, budget_bytes);
  written -= written % entity_.sdu_bytes;
  entity_.backlog -= written;
  if (written != 0) {
    entity_.factory.pumped.emplace_back(entity_.bearer.ue,
                                        static_cast<DrbId>(entity_.bearer.lcid - drb_lcid(0)));
  }
  return written;
}

bool FakePdcp::Tx::work_left() const noexcept { return entity_.work_left; }

void FakePdcp::Tx::on_status(const RlcStatus& status) noexcept {
  const rt::RtExemption exempt;
  entity_.statuses.push_back(status);
  if (status.type == RlcStatus::Type::Barrier) {
    entity_.tx_active = status.bearer.epoch;
  }
}

void FakePdcp::Tx::reconfigure(const PdcpConfig& config) noexcept { entity_.config = config; }

void FakePdcp::Tx::reestablish(uint16_t epoch, const SecurityConfig& security) noexcept {
  const rt::RtExemption exempt;
  entity_.tx_epochs.push_back(epoch);
  entity_.tx_keys.push_back(security);
}

uint16_t FakePdcp::Tx::active_epoch() const noexcept { return entity_.tx_active; }

void FakePdcp::Rx::on_sdu(const RlcRxSdu& sdu) noexcept {
  const rt::RtExemption exempt;
  BufferPtr::adopt(sdu.sdu);
  entity_.received.push_back(sdu);
  if (sdu.barrier) {
    entity_.rx_active = sdu.bearer.epoch;
  }
  if (entity_.when_received) {
    entity_.when_received(entity_);
  }
}

void FakePdcp::Rx::tick(uint64_t now_us) noexcept {
  const rt::RtExemption exempt;
  entity_.ticks.push_back(now_us);
  if (entity_.when_ticked) {
    entity_.when_ticked(entity_);
  }
}

void FakePdcp::Rx::reconfigure(const PdcpConfig& config) noexcept { entity_.rx_config = config; }

void FakePdcp::Rx::reestablish(uint16_t epoch, const SecurityConfig& security) noexcept {
  const rt::RtExemption exempt;
  entity_.rx_epochs.push_back(epoch);
  entity_.rx_keys.push_back(security);
}

uint16_t FakePdcp::Rx::active_epoch() const noexcept { return entity_.rx_active; }

void FakePdcp::Entity::deliver(const Bytes& sdu, uint32_t count, Qfi qfi) {
  const rt::RtExemption exempt;
  // TS 37.324 V17.0.0 figure 6.2.2.3-1
  BufferPtr pdu = factory.blocks.buffer(Bytes{static_cast<uint8_t>(0x80 | qfi)} + sdu, 64);
  BearerId from = bearer;
  from.epoch = rx_active;
  sink.on_drb_sdu(from, count, std::move(pdu));
}

DrbPdcp FakePdcp::open(const BearerId& bearer, const PdcpConfig& config,
                       const SecurityConfig& security, IDrbSink& sink) noexcept {
  const rt::RtExemption exempt;
  Entity& entity = *entities.emplace_back(std::make_unique<Entity>(*this, bearer, sink));
  entity.config = entity.rx_config = config;
  entity.tx_keys = entity.rx_keys = {security};
  return {.tx = &entity.tx, .rx = &entity.rx};
}

void FakePdcp::close(const DrbPdcp& drb) noexcept {
  const rt::RtExemption exempt;
  const auto it = std::find_if(entities.begin(), entities.end(),
                               [&](const auto& entity) { return &entity->tx == drb.tx; });
  GSTACK_ASSERT(it != entities.end() && "close() of a DRB that is not open");
  if ((*it)->when_closed) {
    (*it)->when_closed(**it);
  }
  entities.erase(it);
}

FakePdcp::Entity& FakePdcp::entity(UeKey ue, DrbId drb) {
  const auto it = std::find_if(entities.begin(), entities.end(), [&](const auto& entity) {
    return entity->bearer.ue == ue && entity->bearer.lcid == drb_lcid(drb);
  });
  GSTACK_ASSERT(it != entities.end() && "test: the DRB is not open");
  return **it;
}

bool FakePdcp::has(UeKey ue, DrbId drb) const {
  return std::any_of(entities.begin(), entities.end(), [&](const auto& entity) {
    return entity->bearer.ue == ue && entity->bearer.lcid == drb_lcid(drb);
  });
}

// --- ran-up --------------------------------------------------------------------------------------

Loop::Loop(const UpLimits& limits)
    : wake(make_notifier()),
      ran_cp(make_notifier()),
      out(rings->up_evt, *ran_cp),
      n3(out),
      pdcp(rings->dl_sdu) {
  auto made = RanUp::create({.pdcp = pdcp,
                             .sdap = *sdap,
                             .n3 = n3,
                             .events = out,
                             .up_cmd = rings->up_cmd,
                             .ul_sdu = rings->ul_sdu,
                             .rlc_status = rings->rlc_status,
                             .dl_sdu = rings->dl_sdu,
                             .wake = *wake,
                             .clock = time.clock()},
                            limits);
  GSTACK_ASSERT(static_cast<bool>(made));
  up = std::move(made).value();
}

void Loop::write(const UpCommand& command) {
  UpCommand numbered = command;
  numbered.seq = ++seq_;
  GSTACK_ASSERT(rings->up_cmd.try_push(numbered));
}
void Loop::write(const RlcStatus& status) { GSTACK_ASSERT(rings->rlc_status.try_push(status)); }
void Loop::write(const RlcRxSdu& sdu) { GSTACK_ASSERT(rings->ul_sdu.try_push(sdu)); }

bool Loop::turn() {
  const rt::RtScope scope;
  return up->run_once();
}

size_t Loop::run() {
  size_t turns = 1;
  while (turn()) {
    GSTACK_ASSERT(++turns < 100'000 && "ran-up does not come to rest");
  }
  return turns;
}

void Loop::advance_us(uint64_t us) {
  time.advance_us(us);
  run();
}

std::vector<UpEvent> Loop::events() {
  std::vector<UpEvent> all;
  for (UpEvent event{}; rings->up_evt.try_pop(event);) {
    all.push_back(event);
  }
  return all;
}

std::vector<UpEvent> Loop::events(UpEvent::Type type) {
  std::vector<UpEvent> all = events();
  std::erase_if(all, [type](const UpEvent& event) { return event.type != type; });
  return all;
}

void Loop::barrier(UeKey ue, DrbId drb, uint16_t epoch, bool ul, bool dl) {
  if (ul) {
    write(RlcRxSdu{.bearer = bearer(ue, drb, epoch), .sdu = {}, .barrier = true});
  }
  if (dl) {
    write(
        RlcStatus{.type = RlcStatus::Type::Barrier, .bearer = bearer(ue, drb, epoch), .value = 0});
  }
}

}  // namespace gstack::ran::test
