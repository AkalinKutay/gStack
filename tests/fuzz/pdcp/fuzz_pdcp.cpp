// PDUs from the air into the PDCP of the gNB: raw ones, and ones of a real UE that are changed,
// repeated and reordered, with re-establishments and timers in between. The sanitizers watch the
// memory, the pools find a right that is lost; the sinks check the order.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "tests/ran/pdcp/support.h"

namespace gstack::ran::test {
namespace {

class Input {
 public:
  explicit Input(std::span<const uint8_t> bytes) : bytes_(bytes) {}
  bool empty() const noexcept { return bytes_.empty(); }
  uint8_t octet() {
    if (bytes_.empty()) {
      return 0;
    }
    const uint8_t value = bytes_.front();
    bytes_ = bytes_.subspan(1);
    return value;
  }
  std::span<const uint8_t> take(size_t n) {
    const std::span<const uint8_t> taken = bytes_.first(std::min(n, bytes_.size()));
    bytes_ = bytes_.subspan(taken.size());
    return taken;
  }

 private:
  std::span<const uint8_t> bytes_;
};

class DrbSink final : public IDrbSink {
 public:
  void on_drb_sdu(const BearerId& bearer, uint32_t count, BufferPtr sdu) noexcept override {
    GSTACK_ASSERT(sdu && !sdu.bytes().empty() && sdu.bytes().size() <= 9000);
    GSTACK_ASSERT(!last_ || count > *last_ || (!am && bearer.epoch != epoch_));
    last_ = count;
    epoch_ = bearer.epoch;
  }
  void on_drb_integrity_failure(const BearerId&, uint32_t) noexcept override {
    GSTACK_ASSERT(integrity);
  }
  void on_count_threshold(const BearerId&, uint32_t) noexcept override {}

  bool am = false, integrity = false;

 private:
  std::optional<uint32_t> last_;
  uint16_t epoch_ = 0;
};

class SrbSink final : public ISrbSink {
 public:
  void on_srb_sdu(UeKey, Lcid, const BufferView& message) override {
    GSTACK_ASSERT(!message.bytes().empty());
  }
  void on_srb_integrity_failure(UeKey, Lcid) override {}
  void on_srb_stuck(UeKey, Lcid) override {}
};

// Everything that is too slow to make for each input.
struct Side {
  explicit Side(PdcpSide side)
      : drbs(make_drb_pdcp_factory(side,
                                   {.out = *dl_sdu, .packets = *small, .large_packets = *large},
                                   {.drbs = 1, .tx_sdus = 300})),
        srbs(make_srb_pdcp_factory(side, *dl_srb, *small, *large)) {}

  std::vector<Bytes> sent() {
    std::vector<Bytes> pdus;
    for (RlcSdu sdu{}; dl_sdu->try_pop(sdu) || dl_srb->try_pop(sdu);) {
      const BufferPtr pdu = BufferPtr::adopt(sdu.sdu);
      pdus.emplace_back(pdu.bytes().begin(), pdu.bytes().end());
    }
    return pdus;
  }

  // The PDCP may use up small, but not what the test takes its SDUs from.
  Pool small{2304, 400}, large{9344, 4}, blocks{16384, 200}, sdus{2304, 320};
  std::unique_ptr<DlSduRing> dl_sdu = std::make_unique<DlSduRing>();
  std::unique_ptr<DlSrbRing> dl_srb = std::make_unique<DlSrbRing>();
  std::unique_ptr<IDrbPdcpFactory> drbs;
  std::unique_ptr<ISrbPdcpFactory> srbs;
};

SecurityConfig keys(uint8_t flags, uint8_t seed) {
  constexpr NeaId kNea[] = {NeaId::Nea0, NeaId::Nea1, NeaId::Nea2, NeaId::Nea2};
  SecurityConfig config = security(kNea[flags & 3], (flags & 4) != 0 ? NiaId::Nia1 : NiaId::Nia2,
                                   (flags & 8) != 0, seed);
  return config;
}

// PDUs of the UE, some of them with a change, in any order.
class Air {
 public:
  void add(std::vector<Bytes> pdus) {
    for (Bytes& pdu : pdus) {
      if (pdus_.size() < 64) {
        pdus_.push_back(std::move(pdu));
      }
    }
  }
  Bytes pick(Input& input) const {
    if (pdus_.empty()) {
      return {};
    }
    Bytes pdu = pdus_[input.octet() % pdus_.size()];
    const uint8_t change = input.octet();
    if ((change & 3) == 1) {
      pdu.at(input.octet() % pdu.size()) ^= static_cast<uint8_t>(change | 1);
    } else if ((change & 3) == 2) {
      pdu.resize(change % (pdu.size() + 1));
    }
    return pdu;
  }

 private:
  std::vector<Bytes> pdus_;
};

void fuzz_drb(Input& input, Side& gnb, Side& ue) {
  const uint8_t flags = input.octet(), algorithms = input.octet(), t_reordering = input.octet();
  DrbSink sink, ue_sink;
  PdcpConfig config = (flags & 1) != 0 ? am_config() : um_config();
  config.sn_bits = (flags & 2) != 0 ? 18 : 12;
  config.sdap_ul_header = (flags & 4) != 0;
  config.sdap_dl_header = (flags & 8) != 0;
  config.status_report_required = (flags & 16) != 0;
  config.t_reordering_ms = t_reordering == 255 ? kInf16 : t_reordering;
  sink.am = ue_sink.am = config.rlc_am;
  sink.integrity = ue_sink.integrity = (algorithms & 8) != 0;
  uint16_t epoch = 1;
  const auto bearer = [](uint16_t of) {
    return BearerId{.ue = kUe, .lcid = drb_lcid(kDrb), .epoch = of};
  };
  const DrbPdcp drb = gnb.drbs->open(bearer(epoch), config, keys(algorithms, 1), sink);
  const DrbPdcp peer = ue.drbs->open(bearer(epoch), config, keys(algorithms, 1), ue_sink);
  Air air;
  uint64_t now = 1;
  const auto receive = [&](std::span<const uint8_t> pdu) {
    drb.rx->on_sdu({.bearer = bearer(drb.rx->active_epoch()),
                    .sdu = gnb.blocks.buffer(pdu).release(),
                    .barrier = false});
  };
  const auto barrier = [&](const DrbPdcp& of, uint16_t to, bool rx) {
    if (rx) {
      of.rx->on_sdu({.bearer = bearer(to), .sdu = {}, .barrier = true});
    } else {
      of.tx->on_status({.type = RlcStatus::Type::Barrier, .bearer = bearer(to), .value = 0});
    }
  };
  while (!input.empty()) {
    const uint8_t action = input.octet();
    switch (action & 7) {
      case 0:
      case 1:
        receive(input.take(action >> 3));
        break;
      case 2:  // the UE sends
        for (int i = 0; i <= action >> 5; ++i) {
          peer.tx->on_sdu(ue.sdus.buffer(bytes_of(action, 4 + (action >> 3)), 16),
                          static_cast<uint32_t>(now));
        }
        peer.tx->pump(UINT32_MAX);
        air.add(ue.sent());
        break;
      case 3:
      case 4:
        receive(air.pick(input));
        break;
      case 5:
        now += uint64_t{action} / 8 * 3000;
        drb.rx->tick(now);
        peer.rx->tick(now);
        break;
      case 6: {  // a re-establishment, with the barriers in either order
        ++epoch;
        const SecurityConfig next = keys(static_cast<uint8_t>((algorithms & 8) | (action >> 3 & 7)),
                                         static_cast<uint8_t>(epoch % 100));
        drb.tx->reestablish(epoch, next);
        drb.rx->reestablish(epoch, next);
        peer.tx->reestablish(epoch, next);
        peer.rx->reestablish(epoch, next);
        const bool rx_first = (action & 0x80) != 0;
        barrier(drb, epoch, rx_first);
        drb.tx->pump(200);
        receive(air.pick(input));
        barrier(drb, epoch, !rx_first);
        barrier(peer, epoch, true);
        barrier(peer, epoch, false);
        break;
      }
      default:  // the gNB sends, and RLC reports something
        drb.tx->on_sdu(gnb.sdus.buffer(bytes_of(action, 4 + (action >> 3)), 16),
                       static_cast<uint32_t>(now));
        drb.tx->pump(uint32_t{input.octet()} * 8);
        for (const Bytes& pdu : gnb.sent()) {
          peer.rx->on_sdu({.bearer = bearer(peer.rx->active_epoch()),
                           .sdu = ue.blocks.buffer(pdu).release(),
                           .barrier = false});
        }
        drb.tx->on_status(
            {.type = (action & 8) != 0 ? RlcStatus::Type::Delivered : RlcStatus::Type::TxFill,
             .bearer = bearer(drb.tx->active_epoch()),
             .value = input.octet()});
        break;
    }
  }
  gnb.drbs->close(drb);
  ue.drbs->close(peer);
  // A closed DRB keeps what RLC still has; here the next one to open gives it back.
  for (Side* side : {&gnb, &ue}) {
    side->sent();
    side->drbs->close(side->drbs->open(bearer(1), config, keys(algorithms, 1), sink));
  }
}

void fuzz_srb(Input& input, Side& gnb, Side& ue) {
  SrbSink sink;
  const BearerId bearer{.ue = kUe, .lcid = 1, .epoch = 1};
  const std::unique_ptr<ISrbPdcp> srb = gnb.srbs->create(bearer, sink);
  const std::unique_ptr<ISrbPdcp> peer = ue.srbs->create(bearer, sink);
  Air air;
  while (!input.empty()) {
    const uint8_t action = input.octet();
    const std::span<const uint8_t> raw =
        (action & 3) == 0 ? input.take(action >> 2) : std::span<const uint8_t>{};
    const Bytes pdu = (action & 3) == 1 ? air.pick(input) : Bytes(raw.begin(), raw.end());
    if ((action & 3) <= 1) {
      srb->on_sdu({.bearer = bearer, .sdu = gnb.blocks.buffer(pdu).release(), .barrier = false});
    } else if ((action & 3) == 2) {
      peer->send(ue.sdus.buffer(bytes_of(action, 1 + (action >> 2)), 2));
      air.add(ue.sent());
    } else {
      const SecurityConfig config = keys(static_cast<uint8_t>(action >> 2 | 8), 1);
      ((action & 64) != 0 ? *srb : *peer).set_tx_security(config);
      ((action & 64) != 0 ? *srb : *peer).set_rx_security(config);
    }
  }
}

}  // namespace
}  // namespace gstack::ran::test

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  using namespace gstack::ran::test;
  static Side gnb(gstack::ran::PdcpSide::Gnb), ue(gstack::ran::PdcpSide::Ue);
  Input input({data, size});
  if ((input.octet() & 3) != 0) {
    fuzz_drb(input, gnb, ue);
  } else {
    fuzz_srb(input, gnb, ue);
  }
  // Nothing may be left of this input.
  GSTACK_ASSERT(gnb.small.free_blocks() == 400 && ue.small.free_blocks() == 400);
  GSTACK_ASSERT(gnb.blocks.free_blocks() == 200 && ue.blocks.free_blocks() == 200);
  GSTACK_ASSERT(gnb.sdus.free_blocks() == 320 && ue.sdus.free_blocks() == 320);
  return 0;
}
