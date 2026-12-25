#include "tests/ran/fakes/fake_srb_pdcp.h"

#include <algorithm>
#include <string>

namespace gstack::ran::fakes {
namespace {

constexpr uint32_t kHeader = 2, kMacI = 4, kSns = 4096, kWindow = kSns / 2;

std::optional<uint8_t> applied(bool on, const std::array<uint8_t, 16>& key) {
  return on ? std::optional{key[0]} : std::nullopt;
}

}  // namespace

std::vector<uint8_t> encode(const ToySrbPdu& pdu) {
  std::vector<uint8_t> bytes;
  bytes.push_back(static_cast<uint8_t>(pdu.sn >> 8));
  bytes.push_back(static_cast<uint8_t>(pdu.sn));
  for (const uint8_t byte : pdu.message) {
    bytes.push_back(byte);
  }
  for (const std::optional<uint8_t>& key : {pdu.cipher, pdu.integrity}) {
    bytes.push_back(key ? 1 : 0);
    bytes.push_back(key.value_or(0));
  }
  return bytes;
}

ToySrbPdu decode_srb_pdu(std::span<const uint8_t> bytes) {
  GSTACK_ASSERT(bytes.size() > kHeader + kMacI && "no PDU of an SRB");
  const std::span<const uint8_t> end = bytes.last(kMacI);
  const auto key = [&](size_t at) {
    return end[at] != 0 ? std::optional{end[at + 1]} : std::nullopt;
  };
  return {.sn = static_cast<uint16_t>(bytes[0] << 8 | bytes[1]),
          .cipher = key(0),
          .integrity = key(2),
          .message = copy_of(bytes.subspan(kHeader, bytes.size() - kHeader - kMacI))};
}

std::unique_ptr<ISrbPdcp> FakeSrbPdcp::create(const BearerId& bearer, ISrbSink& sink) {
  ran_.record("SrbPdcp.create");
  GSTACK_ASSERT(bearer.ue != kNoUe && (bearer.lcid == 1 || bearer.lcid == 2) && "SRB1 or SRB2");
  GSTACK_ASSERT(!entities_.contains({bearer.ue.index, bearer.lcid}) &&
                "the SRB exists already, perhaps of the last UE with this index");
  auto entity = std::make_unique<Entity>(*this, bearer, sink);
  entities_.emplace(std::pair{bearer.ue.index, bearer.lcid}, entity.get());
  return entity;
}

FakeSrbPdcp::Entity& FakeSrbPdcp::entity(UeKey ue, Lcid lcid) {
  const auto it = entities_.find({ue.index, lcid});
  GSTACK_ASSERT(it != entities_.end() && it->second->bearer().ue == ue && "test: no such SRB");
  return *it->second;
}

FakeSrbPdcp::Entity::Entity(FakeSrbPdcp& owner, const BearerId& bearer, ISrbSink& sink)
    : owner_(owner), bearer_(bearer), sink_(sink) {}

FakeSrbPdcp::Entity::~Entity() {
  owner_.ran_.record("SrbPdcp.destroy");
  GSTACK_ASSERT(!delivering_ && "destroyed from inside on_srb_sdu()");
  owner_.entities_.erase({bearer_.ue.index, bearer_.lcid});
}

void FakeSrbPdcp::Entity::enter(const char* method) const {
  owner_.ran_.record(std::string("SrbPdcp.") + method);
}

uint32_t FakeSrbPdcp::Entity::send(BufferPtr rrc_pdu) {
  enter("send");
  GSTACK_ASSERT(rrc_pdu && "send() without a message");
  // 9.5: until the barrier only the RRCReconfiguration of the refresh goes out, on SRB1.
  GSTACK_ASSERT((!refresh_ || (bearer_.lcid == 1 && !sent_in_refresh_)) &&
                "a second message before the barrier of a key refresh");
  sent_in_refresh_ = refresh_.has_value();
  const BufferRef window = rrc_pdu.release();
  BufferPtr pdu = BufferPtr::adopt(window);
  GSTACK_ASSERT(window.len > 0 && window.offset >= kHeader &&
                window.block->capacity - window.offset - window.len >= kMacI &&
                "no room for the header and the MAC-I around the message");
  const uint32_t sn = tx_next_++ % kSns;
  const std::vector<uint8_t> bytes = encode({.sn = static_cast<uint16_t>(sn),
                                             .cipher = applied(tx_.cipher, tx_.k_enc),
                                             .integrity = applied(tx_.integrity, tx_.k_int),
                                             .message = copy_of(pdu.bytes())});
  pdu.set_window(window.offset - kHeader, window.len + kHeader + kMacI);
  std::copy(bytes.begin(), bytes.end(), pdu.bytes().begin());
  const RlcSdu sdu{.bearer = bearer_, .sdu = pdu.release(), .pdcp_sn = sn, .arrival_us = 0};
  GSTACK_ASSERT(owner_.rings_.dl_srb.try_push(sdu) && "dl_srb is full");
  return sn;
}

// A message of the old epoch after a re-establishment, and the barrier that belongs to it, are
// late.
void FakeSrbPdcp::Entity::on_sdu(const RlcRxSdu& sdu) {
  enter("on_sdu");
  GSTACK_ASSERT(!delivering_ && "on_sdu() from inside on_srb_sdu()");
  const BufferPtr data = BufferPtr::adopt(sdu.sdu);
  GSTACK_ASSERT(sdu.bearer.ue == bearer_.ue && sdu.bearer.lcid == bearer_.lcid &&
                "SDU of another bearer");
  GSTACK_ASSERT(sdu.barrier != static_cast<bool>(data) && "a barrier has no data, an SDU has");
  if (sdu.barrier) {
    if (refresh_ && refresh_->epoch == sdu.bearer.epoch) {
      start_epoch(refresh_->epoch, refresh_->config);
    }
    return;
  }
  if (sdu.bearer.epoch != bearer_.epoch) {
    return;
  }
  // RCVD_COUNT of TS 38.323 5.2.2.1
  const uint32_t sn = decode_srb_pdu(data.bytes()).sn;
  const uint32_t ahead = (sn - rx_next_) % kSns;
  if (ahead < kWindow) {
    waiting_.emplace(rx_next_ + ahead, copy_of(data.bytes()));
  }
  deliver();
}

void FakeSrbPdcp::Entity::deliver() {
  delivering_ = true;
  for (auto next = waiting_.find(rx_next_); next != waiting_.end();
       next = waiting_.find(rx_next_)) {
    ToySrbPdu pdu = decode_srb_pdu(next->second);
    waiting_.erase(next);
    // Checked now and not on arrival: the sink may have changed the configuration meanwhile.
    const BufferPtr message = owner_.ran_.buffer(pdu.message);
    const auto size = static_cast<uint32_t>(pdu.message.size());
    if (pdu.integrity != applied(rx_.integrity, rx_.k_int) ||
        pdu.cipher != applied(rx_.cipher, rx_.k_enc)) {
      if (unprotected_left_ > 0 && !pdu.integrity && !pdu.cipher &&
          sink_.on_srb_unprotected(bearer_.ue, bearer_.lcid, BufferView(message, 0, size))) {
        unprotected_left_ = std::max(unprotected_left_ - 1, 0);
        ++rx_next_;
        continue;
      }
      sink_.on_srb_integrity_failure(bearer_.ue, bearer_.lcid);
      break;
    }
    unprotected_left_ = 0;
    ++rx_next_;
    sink_.on_srb_sdu(bearer_.ue, bearer_.lcid, BufferView(message, 0, size));
  }
  delivering_ = false;
}

void FakeSrbPdcp::Entity::set_tx_security(const SecurityConfig& config) {
  enter("set_tx_security");
  GSTACK_ASSERT((config.integrity || !config.cipher) && "an SRB is never ciphered alone");
  GSTACK_ASSERT(!refresh_ && "the key changes at the barrier");
  tx_ = config;
}

void FakeSrbPdcp::Entity::set_rx_security(const SecurityConfig& config) {
  enter("set_rx_security");
  GSTACK_ASSERT((config.integrity || !config.cipher) && "an SRB is never ciphered alone");
  GSTACK_ASSERT(!refresh_ && "the key changes at the barrier");
  // From the SecurityModeCommand on (interfaces.h, on_srb_unprotected())
  const bool is_smc = bearer_.lcid == 1 && !rx_.integrity && config.integrity && !config.cipher;
  unprotected_left_ = is_smc ? 4 : 0;
  rx_ = config;
}

void FakeSrbPdcp::Entity::reestablish(uint16_t epoch, const SecurityConfig& config,
                                      bool at_barrier) {
  enter("reestablish");
  GSTACK_ASSERT(config.integrity && "re-establishment needs AS security");
  GSTACK_ASSERT(epoch != bearer_.epoch && "re-established twice for one epoch");
  if (at_barrier) {
    GSTACK_ASSERT(!refresh_ && "a second key refresh before the barrier of the first");
    refresh_ = Refresh{.epoch = epoch, .config = config};
    sent_in_refresh_ = false;
  } else {
    start_epoch(epoch, config);
  }
}

void FakeSrbPdcp::Entity::start_epoch(uint16_t epoch, const SecurityConfig& config) {
  bearer_.epoch = epoch;
  tx_ = rx_ = config;
  tx_next_ = rx_next_ = 0;
  unprotected_left_ = 0;
  waiting_.clear();
  refresh_.reset();
}

}  // namespace gstack::ran::fakes
