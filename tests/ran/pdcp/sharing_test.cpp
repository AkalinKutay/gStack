// The buffers of the downlink are for all UEs (ran-protocols.md 4.2, 9.1): the sizes here are those
// of the gNB.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <numeric>
#include <random>
#include <span>
#include <utility>
#include <vector>

#include "common/metrics/metrics.h"
#include "tests/ran/pdcp/support.h"

namespace gstack::ran::test {
namespace {

constexpr uint32_t kSmallBlocks = 16384, kLargeBlocks = 512;
constexpr DrbPdcpLimits kLimits;
constexpr size_t kReserve = kSmallBlocks - kLimits.tx_sdus - kLimits.rx_copies;
constexpr size_t kOwn = 16;           // of every open DRB (4.2)
constexpr size_t kKept = 128 * kOwn;  // for DRBs that will be opened

// What the first DRB that takes all it can get ends up with, while so many are open: 384 or fewer.
constexpr size_t first_share(size_t open) {
  return kOwn + (kLimits.tx_sdus - kOwn * open - kKept) / 2 + 1;
}

// The same for pkt_up_large, where 128 DRBs have one place each.
constexpr size_t kFirstLargeShare = 1 + (kLimits.tx_large_sdus - 128) / 2 + 1;

// A PDCP with the pools of ran-up, and an RLC for each DRB.
class Cell {
 public:
  enum class Rlc : uint8_t {
    Closed,       // sends nothing, as between a re-establishment and ResumeBearers
    Unconfirmed,  // sends everything, but the UE confirms nothing
    Working
  };
  struct Drb {
    struct Sdu {
      uint32_t sn;
      uint64_t confirmed_us;
      BufferPtr sdu;
    };
    BearerId bearer{};
    Rlc rlc = Rlc::Working;
    uint64_t confirms_after_us = 0;
    DrbPdcp pdcp{};
    std::deque<Sdu> sdus;     // sent, not confirmed
    std::deque<Sdu> waiting;  // in RLC, not sent yet
    double credit = 0;        // bytes of the radio
    size_t sent = 0, lost_at_n3 = 0;
  };

  // A UE has 16 DRBs.
  Drb& open(const PdcpConfig& config, Rlc rlc) {
    const size_t number = drbs_.size();
    Drb& drb = drbs_.emplace_back();
    drb.bearer = {.ue = {UeIndex{static_cast<uint16_t>(number / kMaxDrb)}, 7},
                  .lcid = drb_lcid(static_cast<DrbId>(1 + number % kMaxDrb)),
                  .epoch = 1};
    drb.rlc = rlc;
    drb.pdcp = factory_->open(drb.bearer, config, SecurityConfig{}, sink_);
    GSTACK_ASSERT(drb.pdcp.tx != nullptr);
    return drb;
  }
  void close(Drb& drb) { factory_->close(drb.pdcp); }
  // So many at the same time, with SDUs.
  void open_and_close(size_t drbs) {
    for (size_t i = 0; i < drbs; ++i) {
      Drb& drb = open(am_config(), Rlc::Working);
      packet(drb, 100);
      packet(drb, 9000);
    }
    for (size_t i = 0; i < drbs; ++i) {
      close(drbs_.back());
      drbs_.pop_back();
    }
  }
  // What the radio carries in a millisecond. All DRBs with data get the same.
  void limit_radio(double bytes) { radio_bytes_ = bytes; }

  // From the N3 port, which needs a block before it knows whose packet comes.
  void packet(Drb& drb, uint32_t size) {
    BufferPtr buffer = size <= 2160 ? (*small_).try_acquire() : (*large_).try_acquire();
    if (!buffer) {
      ++drb.lost_at_n3;
      return;
    }
    buffer.set_window(16, size);
    const rt::RtScope scope;
    drb.pdcp.tx->on_sdu(std::move(buffer), static_cast<uint32_t>(now_us_));
  }
  // As many packets as PDCP takes.
  void fill(Drb& drb, uint32_t size) {
    const uint64_t before = refused_.value();
    while (refused_.value() == before && drb.lost_at_n3 == 0) {
      packet(drb, size);
    }
  }
  // Both ends have new keys, and the UE reports all SDUs that were sent but the first.
  void reestablish(Drb& drb, uint32_t sdus) {
    drb.waiting.clear();
    drb.sdus.clear();
    ++drb.bearer.epoch;
    drb.pdcp.tx->reestablish(drb.bearer.epoch, SecurityConfig{});
    drb.pdcp.rx->reestablish(drb.bearer.epoch, SecurityConfig{});
    drb.pdcp.tx->on_status({.type = RlcStatus::Type::Barrier, .bearer = drb.bearer, .value = 0});
    drb.pdcp.rx->on_sdu({.bearer = drb.bearer, .sdu = {}, .barrier = true});
    Bytes report(5 + sdus / 8, 0xFF);  // TS 38.323 V17.5.0 6.2.3.1: the header with FMC = 0
    std::fill_n(report.begin(), 5, uint8_t{0});
    drb.pdcp.rx->on_sdu(
        {.bearer = drb.bearer, .sdu = small_.buffer(report).release(), .barrier = false});
  }
  // One millisecond of ran-up and ran-slot.
  void step() {
    now_us_ += 1000;
    for (Drb& drb : drbs_) {
      const rt::RtScope scope;
      drb.pdcp.rx->tick(now_us_);
      while (drb.pdcp.tx->pump(UINT32_MAX) != 0) {
      }
    }
    for (RlcSdu sdu{}; ring_->try_pop(sdu);) {
      Drb& drb =
          drbs_[static_cast<size_t>(sdu.bearer.ue.index) * kMaxDrb + sdu.bearer.lcid - drb_lcid(1)];
      drb.waiting.push_back(
          {.sn = sdu.pdcp_sn, .confirmed_us = 0, .sdu = BufferPtr::adopt(sdu.sdu)});
    }
    const auto active = std::count_if(drbs_.begin(), drbs_.end(), [](const Drb& drb) {
      return drb.rlc != Rlc::Closed && !drb.waiting.empty();
    });
    for (Drb& drb : drbs_) {
      if (drb.rlc != Rlc::Closed) {
        send(drb, radio_bytes_ / static_cast<double>(std::max<ptrdiff_t>(active, 1)));
      }
    }
    for (Drb& drb : drbs_) {
      using Type = RlcStatus::Type;
      uint32_t fill = 0;
      for (const Drb::Sdu& sdu : drb.waiting) {
        fill += static_cast<uint32_t>(sdu.sdu.bytes().size());
      }
      while (drb.rlc == Rlc::Working && !drb.sdus.empty() &&
             drb.sdus.front().confirmed_us <= now_us_) {
        const uint32_t sn = drb.sdus.front().sn;
        drb.sdus.pop_front();
        drb.pdcp.tx->on_status({.type = Type::Delivered, .bearer = drb.bearer, .value = sn});
      }
      drb.pdcp.tx->on_status({.type = Type::TxFill, .bearer = drb.bearer, .value = fill});
    }
  }
  void send(Drb& drb, double bytes) {
    drb.credit = drb.waiting.empty() ? 0 : drb.credit + bytes;
    while (!drb.waiting.empty()) {
      const auto size = static_cast<double>(drb.waiting.front().sdu.bytes().size());
      if (drb.credit < size) {
        break;
      }
      drb.credit -= size;
      drb.sdus.push_back(std::move(drb.waiting.front()));
      drb.sdus.back().confirmed_us = now_us_ + drb.confirms_after_us;
      drb.waiting.pop_front();
      ++drb.sent;
    }
  }
  size_t used() { return kSmallBlocks - small_.free_blocks(); }
  size_t used_large() { return kLargeBlocks - large_.free_blocks(); }

 private:
  const metrics::Counter& refused_ = metrics::counter("pdcp_tx_dropped", "queue");
  Pool small_{2304, kSmallBlocks}, large_{9344, kLargeBlocks};
  Sink sink_;
  std::unique_ptr<DlSduRing> ring_ = std::make_unique<DlSduRing>();
  std::unique_ptr<IDrbPdcpFactory> factory_ = make_drb_pdcp_factory(
      PdcpSide::Gnb, {.out = *ring_, .packets = *small_, .large_packets = *large_}, kLimits);
  std::deque<Drb> drbs_;  // their SDUs go before the pools
  uint64_t now_us_ = 0;
  double radio_bytes_ = 1e9;
};

PdcpConfig without_discard(PdcpConfig config) {
  config.discard_ms = kInf16;  // 5QI 5 (6.8.2)
  return config;
}

// A UDP stream of 87 Mb/s in packets of 100 bytes, more than its UE takes, and a voice call of
// another UE: a packet every 20 ms.
TEST(PdcpSharing, AFloodLeavesRoomForVoice) {
  for (const Cell::Rlc rlc : {Cell::Rlc::Closed, Cell::Rlc::Unconfirmed}) {
    Cell cell;
    Cell::Drb& flood = cell.open(without_discard(am_config()), rlc);
    Cell::Drb& voice = cell.open(um_config(), Cell::Rlc::Working);
    size_t spoken = 0;
    for (int ms = 0; ms < 2000; ++ms) {
      for (int i = 0; i < 109; ++i) {
        cell.packet(flood, 100);
      }
      if (ms % 20 == 0) {
        cell.packet(voice, 93);
        ++spoken;
      }
      cell.step();
    }
    EXPECT_EQ(voice.lost_at_n3, 0U);
    EXPECT_EQ(voice.sent, spoken);
    EXPECT_EQ(flood.lost_at_n3, 0U) << "the pool was empty";
    EXPECT_EQ(cell.used(), first_share(2));
  }
}

// Another flood leaves as much as it takes. The one that was there first gives nothing back here.
TEST(PdcpSharing, EveryFloodLeavesSomething) {
  Cell cell;
  std::vector<Cell::Drb*> floods(3);
  for (Cell::Drb*& flood : floods) {
    flood = &cell.open(without_discard(am_config()), Cell::Rlc::Unconfirmed);
  }
  for (int i = 0; i < 10'000; ++i) {
    cell.packet(*floods[0], 100);
  }
  const size_t first = cell.used();
  EXPECT_EQ(first, first_share(3));
  for (int i = 0; i < 20'000; ++i) {
    cell.packet(*floods[1], 100);
    cell.packet(*floods[2], 1400);
  }
  const size_t shared_left = kLimits.tx_sdus - 2 * kOwn - kKept - first;
  EXPECT_NEAR(static_cast<double>(cell.used() - first),
              2.0 * kOwn + 2.0 / 3 * static_cast<double>(shared_left), 3);
  Cell::Drb& late = cell.open(um_config(), Cell::Rlc::Working);
  for (int i = 0; i < 100; ++i) {
    cell.packet(late, 93);
    cell.step();
  }
  EXPECT_EQ(late.sent, 100U);
  EXPECT_EQ(late.lost_at_n3, 0U);
}

// DRBs that give nothing back fill up one after the other: each takes half of what the ones before
// it have left. A voice call and a stream of 5 Mb/s lose nothing, whether their DRBs were open
// before or are opened then. There are up to 512 DRBs: 16 of each UE (ran-protocols.md 5).
TEST(PdcpSharing, FloodsOneAfterTheOtherLeaveRoom) {
  struct Case {
    size_t floods;
    bool opened_late;
    int duration_ms;  // shorter where there is more to do in each
  };
  // The first ones also with TSan
  const std::vector<Case> cases{{13, false, 2000}, {30, true, 2000},  {1, true, 2000},
                                {100, true, 500},  {510, false, 500}, {12, true, 2000},
                                {13, true, 2000},  {30, false, 2000}};
  for (const Case& c : std::span(cases).first(cases.size() / kFewer)) {
    for (const Cell::Rlc rlc : {Cell::Rlc::Closed, Cell::Rlc::Unconfirmed}) {
      Cell cell;
      Cell::Drb *voice = nullptr, *web = nullptr;
      const auto open_others = [&] {
        voice = &cell.open(um_config(), Cell::Rlc::Working);
        web = &cell.open(am_config(), Cell::Rlc::Working);
        web->confirms_after_us = 20'000;
      };
      if (!c.opened_late) {
        open_others();
      }
      std::vector<Cell::Drb*> floods;
      for (size_t i = 0; i < c.floods; ++i) {
        floods.push_back(&cell.open(without_discard(am_config()), rlc));
        cell.fill(*floods.back(), 100);
      }
      if (c.opened_late) {
        open_others();
      }
      size_t spoken = 0, loaded = 0;
      double due = 0;
      for (int ms = 0; ms < c.duration_ms + 20; ++ms) {
        if (ms < c.duration_ms && ms % 20 == 0) {
          cell.packet(*voice, 93);
          ++spoken;
        }
        for (due += ms < c.duration_ms ? 5e6 / 8 / 1000 / 1400 : 0; due >= 1; --due) {
          cell.packet(*web, 1400);
          ++loaded;
        }
        cell.step();
        if (ms % 100 == 0) {
          for (Cell::Drb* flood : floods) {
            cell.packet(*flood, 100);
          }
        }
      }
      EXPECT_EQ(voice->sent, spoken) << c.floods << " floods, opened late: " << c.opened_late;
      EXPECT_EQ(web->sent, loaded) << c.floods << " floods, opened late: " << c.opened_late;
      EXPECT_EQ(voice->lost_at_n3 + web->lost_at_n3 + floods.back()->lost_at_n3, 0U);
      EXPECT_LE(cell.used(), kLimits.tx_sdus);
    }
  }
}

// Mb/s that a UE gets next to others, whose DRBs are full or keep getting packets of 100 bytes.
// Its RLC has the confirmation after 20 ms; the UE is offered mbps in SDUs of that size.
double rate_next_to(Cell& cell, const std::vector<Cell::Drb*>& others, double mbps, uint32_t size) {
  constexpr int kWarmUp = 200, kEnd = 700;  // ms
  Cell::Drb& stream = cell.open(am_config(), Cell::Rlc::Working);
  stream.confirms_after_us = 20'000;
  size_t before = 0;
  double due = 0;
  for (int ms = 0; ms < kEnd; ++ms) {
    before = ms == kWarmUp ? stream.sent : before;
    for (Cell::Drb* drb : others) {
      for (int i = 0; i < (drb->rlc == Cell::Rlc::Working ? 60 : 1); ++i) {
        cell.packet(*drb, 100);
      }
    }
    for (due += mbps * 1e6 / 8 / 1000 / size; due >= 1; --due) {
      cell.packet(stream, size);
    }
    cell.step();
  }
  return static_cast<double>((stream.sent - before) * size * 8) / 1000 / (kEnd - kWarmUp);
}

// A few full DRBs do not slow down the others: the places that are kept for DRBs to be opened do
// not count as left, or the full ones would take everything but them.
TEST(PdcpSharing, FullDrbsLeaveRoomForFastOnes) {
  struct Case {
    size_t full;
    bool together;
    uint32_t size;        // of all SDUs
    double offered, got;  // Mb/s
  };
  for (const Case& c : {
           Case{3, false, 1400, 100, 99},
           Case{3, true, 1400, 100, 99},
           Case{6, false, 1400, 50, 49.5},
           Case{6, true, 1400, 100, 99},
           Case{12, false, 1400, 100, 16 * 1400 * 8 / 21e3 * 0.98},  // its own places, every 21 ms
           Case{2, false, 9000, 100, 98.5},
       }) {
    Cell cell;
    std::vector<Cell::Drb*> full(c.full);
    for (Cell::Drb*& drb : full) {
      drb = &cell.open(without_discard(am_config()), Cell::Rlc::Unconfirmed);
      if (!c.together) {
        cell.fill(*drb, c.size);
      }
    }
    for (size_t i = 0; c.together && i < kLimits.tx_sdus; ++i) {
      cell.packet(*full[i % full.size()], c.size);
    }
    EXPECT_GE(rate_next_to(cell, full, c.offered, c.size), c.got)
        << c.full << " full DRBs, together: " << c.together << ", " << c.size << " bytes";
  }
}

// Eight UEs share the 153.9 Mb/s of 40 MHz (4.2): 19.2 Mb/s for each.
TEST(PdcpSharing, FloodsLeaveAUeItsPartOfTheRadio) {
  Cell cell;
  cell.limit_radio(153.9e6 / 8 / 1000);
  std::vector<Cell::Drb*> floods(7);
  for (Cell::Drb*& flood : floods) {
    flood = &cell.open(am_config(), Cell::Rlc::Working);
    flood->confirms_after_us = 20'000;
  }
  EXPECT_GE(rate_next_to(cell, floods, 20, 1400), 153.9 / 8 * 0.97);
}

// As FloodsOneAfterTheOtherLeaveRoom, with SDUs for pkt_up_large, one of them at a time.
TEST(PdcpSharing, FloodsOfLargeSdusLeaveOne) {
  for (const bool opened_late : {false, true}) {
    Cell cell;
    Cell::Drb* other = opened_late ? nullptr : &cell.open(am_config(), Cell::Rlc::Working);
    for (int i = 0; i < 100; ++i) {
      cell.fill(cell.open(without_discard(am_config()), Cell::Rlc::Closed), 9000);
    }
    if (opened_late) {
      other = &cell.open(am_config(), Cell::Rlc::Working);
    }
    for (int i = 0; i < 100; ++i) {
      cell.packet(*other, 9000);
      cell.step();
    }
    EXPECT_EQ(other->sent, 100U);
    EXPECT_LE(cell.used_large(), kLimits.tx_large_sdus);
  }
}

// A UE that reports all SDUs but the first after every re-establishment. They wait for the first
// one without a buffer, but they are not free for the DRB.
TEST(PdcpSharing, ConfirmedSdusKeepTheirPlaces) {
  Cell cell;
  Cell::Drb& drb = cell.open(without_discard(am_config()), Cell::Rlc::Unconfirmed);
  Cell::Drb& voice = cell.open(um_config(), Cell::Rlc::Working);
  for (int i = 0; i < 4; ++i) {
    cell.fill(drb, 100);
    for (int ms = 0; ms < 30; ++ms) {
      cell.step();
    }
    cell.reestablish(drb, static_cast<uint32_t>(first_share(2)));
    cell.step();
  }
  EXPECT_LT(cell.used(), 100U);
  for (int i = 0; i < 100; ++i) {
    cell.packet(voice, 93);
    cell.step();
  }
  EXPECT_EQ(voice.sent, 100U);
}

// One after the other, all DRBs are opened and take what they get. 128 of them find their own
// places (4.2). The others are not refused: what is given back is for them first. Nobody gets the
// places of an idle DRB.
TEST(PdcpSharing, OwnPlacesThatAreMissingComeFirst) {
  using Places = pdcp::TxBuffers;
  Places places(kLimits.tx_sdus, kLimits.tx_large_sdus, kLimits.drbs);
  Places::Share idle;
  places.open(idle);
  std::vector<Places::Share> drbs(kLimits.drbs - 1);
  size_t used = 0;
  for (size_t i = 0; i < drbs.size(); ++i) {
    places.open(drbs[i]);
    while (places.take(false, drbs[i])) {
      ++used;
    }
    if (i < 128) {
      EXPECT_GE(drbs[i].held[0], kOwn) << i;
    }
  }
  EXPECT_EQ(used, kLimits.tx_sdus - kOwn);
  EXPECT_EQ(drbs.back().held[0], 0U);
  for (size_t i = 0; i < kOwn; ++i) {
    EXPECT_TRUE(places.take(false, idle));
  }
  EXPECT_FALSE(places.take(false, idle));
  for (size_t i = 0; i < kOwn; ++i) {
    places.give(false, drbs.front());
  }
  EXPECT_FALSE(places.take(false, drbs.front()));
  for (size_t i = 0; i < kOwn; ++i) {
    EXPECT_TRUE(places.take(false, drbs.back()));
  }
  EXPECT_FALSE(places.take(false, drbs.back()));
}

// The places of DRBs go back when they are closed.
TEST(PdcpSharing, ClosedDrbsHaveNoPlaces) {
  Cell cell;
  for (int i = 0; i < 3; ++i) {
    cell.open_and_close(kLimits.drbs);
  }
  Cell::Drb& drb = cell.open(without_discard(am_config()), Cell::Rlc::Closed);
  cell.fill(drb, 100);
  cell.fill(drb, 9000);
  EXPECT_EQ(cell.used(), first_share(1));
  EXPECT_EQ(cell.used_large(), kFirstLargeShare);
}

// pkt_up_large has a place of their own for 128 DRBs only. The others get shared ones: one of 200
// that takes all it can get ends up with half of the 384 - 128.
TEST(PdcpSharing, LargeSdusOfManyDrbs) {
  Cell cell;
  Cell::Drb* last = nullptr;
  for (int i = 0; i < 200; ++i) {
    last = &cell.open(without_discard(am_config()), Cell::Rlc::Closed);
  }
  cell.fill(*last, 9000);
  EXPECT_EQ(cell.used_large(), (kLimits.tx_large_sdus - 128) / 2 + 1);
}

// However often places are taken and given back, there are as many as before.
TEST(PdcpSharing, PlacesAreNotMadeUp) {
  using Places = pdcp::TxBuffers;
  std::mt19937 random(1);
  Places places(600, 40, 20);
  std::vector<Places::Share> drbs(20);
  std::array<uint32_t, 2> used{};
  const auto first_shares = [&] {
    Places::Share drb;
    places.open(drb);
    for (const bool large : {false, true}) {
      while (places.take(large, drb)) {
      }
    }
    const Places::PerPool held = drb.held;
    for (const bool large : {false, true}) {
      while (drb.held[large] != 0) {
        places.give(large, drb);
      }
    }
    places.close(drb);
    return held;
  };
  // Kept for the others that can be opened: 19 * 16, 19
  const Places::PerPool expected{16 + (600 - 20 * 16) / 2 + 1, 1 + (40 - 20) / 2 + 1};
  EXPECT_EQ(first_shares(), expected);
  for (int round = 0; round < 20; ++round) {
    for (Places::Share& drb : drbs) {
      places.open(drb);
    }
    for (int i = 0; i < 20'000; ++i) {
      Places::Share& drb = drbs[random() % drbs.size()];
      const bool large = random() % 2 != 0;
      if (random() % 2 != 0) {
        used[large] += places.take(large, drb) ? 1U : 0U;
      } else if (drb.held[large] != 0) {
        places.give(large, drb);
        --used[large];
      }
      ASSERT_LE(used[0], 600U);
      ASSERT_LE(used[1], 40U);
    }
    for (Places::Share& drb : drbs) {
      for (const bool large : {false, true}) {
        for (; drb.held[large] != 0; --used[large]) {
          places.give(large, drb);
        }
      }
      places.close(drb);
    }
    ASSERT_EQ(first_shares(), expected) << round;
  }
}

// The signalling of IMS (5QI 5) has no discardTimer.
TEST(PdcpSharing, WithoutADiscardTimerThereIsALimit) {
  Cell cell;
  Cell::Drb& drb = cell.open(without_discard(am_config()), Cell::Rlc::Closed);
  for (int i = 0; i < 40'000; ++i) {
    cell.packet(drb, 500);
  }
  EXPECT_EQ(drb.lost_at_n3, 0U);
  EXPECT_EQ(cell.used(), first_share(1));
  cell.close(drb);
  EXPECT_LT(cell.used(), first_share(1));
}

// The large blocks are counted for themselves.
TEST(PdcpSharing, LargeSdusHaveAShareOfTheirOwn) {
  Cell cell;
  Cell::Drb& drb = cell.open(without_discard(am_config()), Cell::Rlc::Closed);
  for (int i = 0; i < 1000; ++i) {
    cell.packet(drb, 9000);
  }
  EXPECT_EQ(drb.lost_at_n3, 0U);
  EXPECT_EQ(cell.used_large(), kFirstLargeShare);
  cell.packet(drb, 100);
  EXPECT_EQ(cell.used(), 1U);
}

// Senders, copies and what has no limit fit into the pools.
TEST(PdcpSharing, TheLimitsFitThePools) {
  constexpr size_t kN3Batch = 32;  // read and written (ran-protocols.md 11)
  EXPECT_GE(kReserve, 2 * (kN3Batch + pdcp::kDeliveriesPerCall));
  EXPECT_LT(kLimits.tx_large_sdus, kLargeBlocks);
}

// RLC reports an SDU before it gives up its right. Until then the buffer is not free.
TEST(PdcpSharing, ABufferCountsUntilRlcHasGivenItUp) {
  for (const bool barrier : {false, true}) {
    End::Setup start;
    start.config = um_config();
    start.security = SecurityConfig{};
    start.tx_sdus = kOwn + 4;  // kOwn + 3 for the only DRB
    End end(start);
    const auto accepted = [&](uint32_t number) {
      const size_t before = end.small.free_blocks();
      end.send(bytes_of(number, 10));
      return end.small.free_blocks() < before;
    };
    for (uint32_t i = 0; i < kOwn + 3; ++i) {
      EXPECT_TRUE(accepted(i));
    }
    EXPECT_FALSE(accepted(kOwn + 3));
    end.pump();
    if (barrier) {
      end.reestablish(2, SecurityConfig{});
      end.tx_barrier(2);
    } else {
      end.delivered(kOwn + 2);
    }
    end.tick(1);
    EXPECT_FALSE(accepted(100));  // the ring still has them
    end.take();
    end.tick(2);
    EXPECT_TRUE(accepted(101));
  }
}

}  // namespace
}  // namespace gstack::ran::test
