#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <map>
#include <numeric>
#include <optional>
#include <random>
#include <set>
#include <span>
#include <vector>

#include "tests/ran/pdcp/support.h"

namespace gstack::ran::test {
namespace {

End::Setup setup(const PdcpConfig& config, const SecurityConfig& security = SecurityConfig{}) {
  End::Setup setup;
  setup.config = config;
  setup.security = security;
  return setup;
}

// A Data PDU without security.
Bytes pdu(uint32_t sn, uint8_t bits, const Bytes& sdu) {
  Bytes bytes;
  if (bits == 18) {
    bytes = {static_cast<uint8_t>(0x80 | sn >> 16), static_cast<uint8_t>(sn >> 8),
             static_cast<uint8_t>(sn)};
  } else {
    bytes = {static_cast<uint8_t>(0x80 | sn >> 8), static_cast<uint8_t>(sn)};
  }
  bytes.insert(bytes.end(), sdu.begin(), sdu.end());
  return bytes;
}
Bytes pdu18(uint32_t sn) { return pdu(sn, 18, bytes_of(sn, 10)); }

// An SDU in a transport block that has others, too.
void receive_from(End& end, const BufferPtr& tb, uint32_t offset, const Bytes& pdu) {
  std::copy(pdu.begin(), pdu.end(), tb.bytes().begin() + offset);
  const RlcRxSdu sdu{.bearer = end.bearer(end.drb().rx.active_epoch()),
                     .sdu = BufferView(tb, offset, static_cast<uint32_t>(pdu.size())).share(),
                     .barrier = false};
  const rt::RtScope scope;
  end.drb().rx.on_sdu(sdu);
}
// `n` SDUs with the COUNTs from `first` on in one transport block.
void receive_block(End& end, uint32_t first, uint32_t n, uint8_t bits = 18) {
  constexpr uint32_t kRoom = 16;
  const BufferPtr tb = end.blocks.buffer(Bytes(size_t{n} * kRoom));
  for (uint32_t i = 0; i < n; ++i) {
    receive_from(end, tb, i * kRoom,
                 pdu((first + i) % (1U << bits), bits, bytes_of(first + i, 10)));
  }
}

std::vector<uint32_t> counts(const Sink& sink) {
  std::vector<uint32_t> counts;
  for (const Delivered& sdu : sink.sdus) {
    counts.push_back(sdu.count);
  }
  return counts;
}
using Counts = std::vector<uint32_t>;

// --- The procedure of TS 38.323 V17.5.0 5.2.2, word for word and without regard to speed ---------

class Model {
 public:
  Model(uint32_t sn_bits, std::optional<uint64_t> t_reordering_us)
      : sn_size_(uint64_t{1} << sn_bits), window_(sn_size_ / 2), t_reordering_(t_reordering_us) {}

  // 5.2.2.1. valid: the MAC-I is right if the COUNT is.
  void receive(uint64_t rcvd_sn, uint64_t sent_count, const Bytes& sdu, uint64_t now) {
    const uint64_t hfn = rx_deliv_ / sn_size_, sn_deliv = rx_deliv_ % sn_size_;
    int64_t rcvd_hfn = static_cast<int64_t>(hfn);
    if (static_cast<int64_t>(rcvd_sn) <
        static_cast<int64_t>(sn_deliv) - static_cast<int64_t>(window_)) {
      rcvd_hfn += 1;
    } else if (rcvd_sn >= sn_deliv + window_) {
      rcvd_hfn -= 1;
    }
    if (rcvd_hfn < 0) {
      return;
    }
    const uint64_t rcvd_count = static_cast<uint64_t>(rcvd_hfn) * sn_size_ + rcvd_sn;
    if (rcvd_count != sent_count) {
      ++failures;
      return;
    }
    if (rcvd_count < rx_deliv_ || received_.count(rcvd_count) != 0) {
      return;
    }
    received_.insert(rcvd_count);
    buffer_.emplace(rcvd_count, sdu);
    if (rcvd_count >= rx_next_) {
      rx_next_ = rcvd_count + 1;
    }
    if (rcvd_count == rx_deliv_) {
      deliver_consecutive(rx_deliv_);
    }
    if (timer_ && rx_deliv_ >= rx_reord_) {
      timer_.reset();
    }
    if (!timer_ && rx_deliv_ < rx_next_) {
      rx_reord_ = rx_next_;
      start(now);
    }
  }

  // 5.2.2.2
  void expire(uint64_t now) {
    if (!timer_ || !t_reordering_ || now < *timer_) {
      return;
    }
    while (!buffer_.empty() && buffer_.begin()->first < rx_reord_) {
      deliver(buffer_.begin()->first);
    }
    deliver_consecutive(rx_reord_);
    timer_.reset();
    if (rx_deliv_ < rx_next_) {
      rx_reord_ = rx_next_;
      start(now);
    }
  }

  std::vector<Delivered> delivered;
  size_t failures = 0;

 private:
  void start(uint64_t now) { timer_ = now + t_reordering_.value_or(0); }
  void deliver(uint64_t count) {
    delivered.push_back(
        {.epoch = kEpoch, .count = static_cast<uint32_t>(count), .sdu = buffer_.at(count)});
    buffer_.erase(count);
  }
  void deliver_consecutive(uint64_t from) {
    while (buffer_.count(from) != 0) {
      deliver(from++);
    }
    rx_deliv_ = from;
  }

  const uint64_t sn_size_, window_;
  const std::optional<uint64_t> t_reordering_;
  uint64_t rx_next_ = 0, rx_deliv_ = 0, rx_reord_ = 0;
  std::optional<uint64_t> timer_;
  std::set<uint64_t> received_;
  std::map<uint64_t, Bytes> buffer_;
};

struct Channel {
  double loss, repeat, late;  // probabilities
  uint32_t spread;            // PDUs that a late one falls behind
};

// Random loss, repetition and reordering. The time moves with every PDU, so the timer started in
// on_sdu() counts from the tick() that comes at the same moment.
void compare_with_model(uint8_t bits, bool am, uint16_t t_reordering_ms, const Channel& channel,
                        uint64_t seed, uint32_t total) {
  PdcpConfig config = am ? am_config() : um_config();
  config.sn_bits = bits;
  config.t_reordering_ms = t_reordering_ms;
  const SecurityConfig keys = security(NeaId::Nea2, NiaId::Nia2, true, 1);
  End::Setup sender = setup(config, keys);
  sender.side = PdcpSide::Ue;
  End ue(sender), gnb(setup(config, keys));
  Model model(bits, t_reordering_ms == kInf16 ? std::nullopt
                                              : std::optional<uint64_t>(t_reordering_ms * 1000));

  std::mt19937_64 random(seed);
  std::uniform_real_distribution<double> chance(0, 1);
  std::multimap<uint64_t, std::pair<uint32_t, Bytes>> air;  // by the time of arrival
  uint64_t now = 1;
  size_t checked = 0;
  const auto receive_until = [&](uint64_t end) {
    while (!air.empty() && air.begin()->first <= end) {
      now = air.begin()->first;
      const auto [count, bytes] = air.begin()->second;
      air.erase(air.begin());
      const size_t before = gnb.sink.sdus.size();
      gnb.receive(bytes);
      model.receive(count % (1U << bits), count, bytes_of(count, 8), now);
      gnb.tick(now);
      model.expire(now);
      if (gnb.sink.sdus.size() < before + pdcp::kDeliveriesPerCall) {
        ASSERT_EQ(gnb.sink.sdus.size(), model.delivered.size()) << "COUNT " << count;
      } else {  // a call has reached its limit, which the model does not have
        ASSERT_LE(gnb.sink.sdus.size(), model.delivered.size()) << "COUNT " << count;
      }
      for (; checked < gnb.sink.sdus.size(); ++checked) {
        ASSERT_EQ(gnb.sink.sdus[checked], model.delivered[checked]);
      }
      ASSERT_EQ(gnb.sink.failures.size(), model.failures);
    }
  };
  for (uint32_t count = 0; count < total; ++count) {
    ue.send(bytes_of(count, 8));
    ue.pump();
    const std::vector<Pdu> pdus = ue.take();
    ASSERT_EQ(pdus.size(), 1U);
    ue.delivered(pdus[0].sn);
    ue.fill(0);
    const uint64_t sent = uint64_t{count} * 100 + 1000;  // us
    do {
      if (chance(random) >= channel.loss) {
        const uint64_t delay =
            chance(random) < channel.late ? random() % (uint64_t{channel.spread} * 100) : 0;
        air.emplace(sent + delay, std::pair{count, pdus[0].bytes});
      }
    } while (chance(random) < channel.repeat);
    receive_until(sent);
    if (testing::Test::HasFatalFailure()) {
      return;
    }
  }
  receive_until(UINT64_MAX);
  while (gnb.sink.sdus.size() < model.delivered.size()) {
    const size_t before = gnb.sink.sdus.size();
    gnb.tick(now);
    ASSERT_GT(gnb.sink.sdus.size(), before);
    for (; checked < gnb.sink.sdus.size(); ++checked) {
      ASSERT_EQ(gnb.sink.sdus[checked], model.delivered[checked]);
    }
  }
  EXPECT_EQ(gnb.sink.sdus.size(), model.delivered.size());
  EXPECT_GT(model.delivered.size(), total * (1 - channel.loss) * 0.5);
}

TEST(PdcpDrbRx, DoesWhatTheStandardSays) {
  const Channel channels[] = {
      {.loss = 0, .repeat = 0.1, .late = 0.3, .spread = 50},
      {.loss = 0.02, .repeat = 0.02, .late = 0.2, .spread = 300},
      {.loss = 0.3, .repeat = 0.3, .late = 0.5, .spread = 20},
      {.loss = 0.001, .repeat = 0, .late = 0.01, .spread = 1000},
  };
  uint64_t seed = 1;
  for (const Channel& channel : std::span(channels).first(std::size(channels) / kFewer)) {
    for (const uint16_t t_reordering_ms : {uint16_t{0}, uint16_t{20}, uint16_t{80}}) {
      compare_with_model(18, true, t_reordering_ms, channel, seed++, 5000);
      compare_with_model(12, false, t_reordering_ms, channel, seed++, 10'000);
      ASSERT_FALSE(HasFatalFailure()) << "seed " << seed;
    }
  }
}

// PDUs that come up to 3000 COUNTs late: for 12 bits that is outside the window, and some get the
// COUNT of the next HFN, which the MAC-I shows.
TEST(PdcpDrbRx, DoesWhatTheStandardSaysOutsideTheWindow) {
  const Channel channel{.loss = 0.01, .repeat = 0.05, .late = 0.05, .spread = 3000};
  compare_with_model(12, false, 20, channel, 101, 20'000);
  compare_with_model(12, true, 80, channel, 102, 20'000);
}

TEST(PdcpDrbRx, WithoutALossNothingWaitsForATimer) {
  compare_with_model(18, true, kInf16, {.loss = 0, .repeat = 0.2, .late = 0.4, .spread = 200}, 201,
                     5000);
}

// --- t-Reordering -----------------------------------------------------------------------------

TEST(PdcpDrbRx, TheTimerNeverExpiresEarly) {
  End end(setup(am_config()));  // 80 ms
  end.tick(1'000'000);
  end.receive(pdu18(1));
  end.tick(1'050'000);  // the time of the arrival is not known; it counts from here
  end.tick(1'129'999);
  EXPECT_TRUE(end.sink.sdus.empty());
  end.receive(pdu18(3));  // does not restart it
  end.tick(1'130'000);
  EXPECT_EQ(counts(end.sink), (Counts{1}));  // RX_REORD was 2
  end.tick(1'209'999);
  EXPECT_EQ(end.sink.sdus.size(), 1U);
  end.tick(1'210'000);  // runs since the last expiry
  EXPECT_EQ(counts(end.sink), (Counts{1, 3}));
  end.receive(pdu18(0));  // given up
  end.receive(pdu18(2));
  end.receive(pdu18(4));
  EXPECT_EQ(counts(end.sink), (Counts{1, 3, 4}));
}

TEST(PdcpDrbRx, AnInfiniteTimerWaits) {
  PdcpConfig config = am_config();
  config.t_reordering_ms = kInf16;
  End end(setup(config));
  end.receive(pdu18(1));
  end.tick(1);
  end.tick(uint64_t{1} << 62);
  EXPECT_TRUE(end.sink.sdus.empty());
  end.receive(pdu18(0));
  EXPECT_EQ(counts(end.sink), (Counts{0, 1}));
}

// 5.2.2.3
TEST(PdcpDrbRx, ANewTimerValueRestartsTheTimer) {
  PdcpConfig config = am_config();
  End end(setup(config));
  const auto reconfigure = [&](uint16_t t_reordering_ms) {
    config.t_reordering_ms = t_reordering_ms;
    const rt::RtScope scope;
    end.drb().rx.reconfigure(config);
  };
  end.receive(pdu18(1));
  end.tick(1000);
  end.receive(pdu18(4));
  reconfigure(80);  // the same value: goes on
  end.tick(81'000);
  EXPECT_EQ(counts(end.sink), (Counts{1}));
  end.receive(pdu18(6));
  reconfigure(20);  // RX_REORD = 7
  end.tick(100'000);
  end.tick(119'999);
  EXPECT_EQ(end.sink.sdus.size(), 1U);
  end.tick(120'000);
  EXPECT_EQ(counts(end.sink), (Counts{1, 4, 6}));
  end.receive(pdu18(8));
  reconfigure(kInf16);
  end.tick(1'000'000'000);
  EXPECT_EQ(end.sink.sdus.size(), 3U);
  reconfigure(0);
  end.tick(1'000'000'001);
  EXPECT_EQ(end.sink.sdus.size(), 4U);
}

TEST(PdcpDrbRxDeathTest, WhatIsFixedCannotBeReconfigured) {
  End end(setup(am_config()));
  PdcpConfig config = am_config();
  config.sdap_ul_header = true;
  EXPECT_DEATH(end.drb().rx.reconfigure(config), "fixed");
}

// --- PDUs that are not taken -------------------------------------------------------------------

TEST(PdcpDrbRx, MalformedPdusAreDropped) {
  End plain(setup(am_config()));
  for (const Bytes& bytes :
       {Bytes{}, Bytes{0x80}, Bytes{0x80, 0}, Bytes{0x80, 0, 0},  // no data
        Bytes{0x20, 1, 2, 3}, Bytes{0x70, 1, 2, 3},               // EHC feedback, reserved type
        Bytes{0x10, 1, 2, 3},                                     // no ROHC here
        Bytes{0x00, 1, 2, 3}}) {                                  // no FMC
    plain.receive(bytes);
  }
  EXPECT_TRUE(plain.sink.sdus.empty());
  plain.receive(pdu18(0));
  EXPECT_EQ(counts(plain.sink), (Counts{0}));

  End end(setup(am_config(), security(NeaId::Nea2, NiaId::Nia2, true, 1)));
  end.receive(Bytes{0x80, 0, 0, 1, 2, 3, 4});  // the MAC-I only
  EXPECT_TRUE(end.sink.failures.empty());
  end.receive(Bytes{0x80, 0, 0, 1, 2, 3, 4, 5});
  EXPECT_EQ(end.sink.failures, (Counts{0}));
  EXPECT_TRUE(end.sink.sdus.empty());
}

// With HFN 0 an SN from the upper half belongs to no COUNT. Without that rule it would move RX_NEXT
// to the end of the COUNTs.
TEST(PdcpDrbRx, ThereIsNoCountBeforeZero) {
  End end(setup(am_config()));
  end.receive(pdu18(131'072));
  end.receive(pdu18(262'143));
  end.receive(pdu18(131'071));
  end.tick(1);
  end.tick(100'000);
  EXPECT_EQ(counts(end.sink), (Counts{131'071}));
}

TEST(PdcpDrbRx, TheLastCountIsNotUsed) {
  End::Setup start = setup(am_config());
  start.first_count = UINT32_MAX - 2;
  End end(start);
  for (const uint32_t sn : {0x3FFFDU, 0x3FFFEU, 0x3FFFFU, 0U}) {
    end.receive(pdu18(sn));
  }
  EXPECT_EQ(counts(end.sink), (Counts{UINT32_MAX - 2, UINT32_MAX - 1}));
  EXPECT_EQ(end.sink.thresholds.size(), 1U);
}

TEST(PdcpDrbRx, AForgedPduCountsAsNotReceived) {
  const SecurityConfig keys = security(NeaId::Nea2, NiaId::Nia2, true, 1);
  End::Setup sender = setup(am_config(), keys);
  sender.side = PdcpSide::Ue;
  End ue(sender), gnb(setup(am_config(), keys));
  for (uint32_t i = 0; i < 3; ++i) {
    ue.send(bytes_of(i, 30));
  }
  const std::vector<Pdu> pdus = ue.take_all();
  Bytes forged = pdus[1].bytes;
  forged.at(10) ^= 1;
  gnb.receive(forged);
  EXPECT_EQ(gnb.sink.failures, (Counts{1}));
  // Every other COUNT, key, bearer or direction is one as well.
  End::Setup other = sender;
  other.drb = kDrb + 1;
  End neighbour(other);
  neighbour.send(bytes_of(0, 30));
  gnb.receive(neighbour.take_all()[0].bytes);
  other = sender;
  other.side = PdcpSide::Gnb;
  End reflected(other);
  reflected.send(bytes_of(0, 30));
  gnb.receive(reflected.take_all()[0].bytes);
  EXPECT_EQ(gnb.sink.failures, (Counts{1, 0, 0}));
  for (const Pdu& pdu : pdus) {
    gnb.receive(pdu.bytes);
  }
  EXPECT_EQ(counts(gnb.sink), (Counts{0, 1, 2}));
  gnb.receive(pdus[1].bytes);  // a repetition is no failure
  EXPECT_EQ(gnb.sink.failures.size(), 3U);
  forged = pdus[0].bytes;  // but a forgery is one, also if its COUNT is over
  forged.back() ^= 0x80;
  gnb.receive(forged);
  EXPECT_EQ(gnb.sink.failures, (Counts{1, 0, 0, 0}));
  EXPECT_EQ(gnb.sink.sdus.size(), 3U);
}

// --- SDAP --------------------------------------------------------------------------------------

// The SDAP header is not ciphered, but protected; an end marker is nothing but this octet
// (TS 37.324 V17.0.0 6.2.3).
TEST(PdcpDrbRx, TheSdapHeaderComesWithTheSdu) {
  PdcpConfig config = am_config();
  config.sdap_ul_header = true;
  const SecurityConfig keys = security(NeaId::Nea2, NiaId::Nia2, true, 1);
  End::Setup sender = setup(config, keys);
  sender.side = PdcpSide::Ue;
  End ue(sender), gnb(setup(config, keys));
  ue.send(Bytes{0x89, 1, 2, 3});
  Bytes sent = ue.take_all()[0].bytes;
  EXPECT_EQ(sent[3], 0x89);
  gnb.receive(sent);
  ASSERT_EQ(gnb.sink.sdus.size(), 1U);
  EXPECT_EQ(gnb.sink.sdus[0].sdu, (Bytes{0x89, 1, 2, 3}));

  ue.send(Bytes{0x8A, 1, 2, 3});
  sent = ue.take_all()[0].bytes;
  sent.at(3) = 0x89;
  gnb.receive(sent);
  EXPECT_EQ(gnb.sink.failures, (Counts{1}));

  End plain(setup(config));
  plain.receive(Bytes{0x80, 0, 0, 0x09});
  ASSERT_EQ(plain.sink.sdus.size(), 1U);
  EXPECT_EQ(plain.sink.sdus[0].sdu, Bytes{0x09});
}

// --- Memory ------------------------------------------------------------------------------------

// ran-protocols.md 9.3: 128 blocks of L1 at most, the rest is copied.
TEST(PdcpDrbRx, WaitingSdusKeepFewBlocksOfL1) {
  End end(setup(am_config()));
  const size_t blocks = end.blocks.free_blocks(), own = end.small.free_blocks();
  for (uint32_t sn = 1; sn <= 200; ++sn) {
    end.receive(pdu18(sn));
  }
  EXPECT_EQ(end.blocks.free_blocks(), blocks - 128);
  EXPECT_EQ(end.small.free_blocks(), own - 72);
  end.receive(pdu18(0));
  ASSERT_EQ(end.sink.sdus.size(), 201U);
  for (uint32_t i = 0; i <= 200; ++i) {
    EXPECT_EQ(end.sink.sdus[i], (Delivered{.epoch = kEpoch, .count = i, .sdu = bytes_of(i, 10)}));
  }
  EXPECT_EQ(end.blocks.free_blocks(), blocks);
  EXPECT_EQ(end.small.free_blocks(), own);
}

// The first one with a COUNT counts, and only that one keeps a block.
TEST(PdcpDrbRx, ARepetitionOfAnSduThatWaitsIsDropped) {
  End end(setup(am_config()));
  const size_t blocks = end.blocks.free_blocks(), own = end.small.free_blocks();
  end.receive(pdu18(1));
  for (uint32_t i = 0; i < 300; ++i) {
    end.receive(pdu(1, 18, bytes_of(1000 + i, 10)));
  }
  end.receive(pdu18(2));
  EXPECT_EQ(end.blocks.free_blocks(), blocks - 2);
  EXPECT_EQ(end.small.free_blocks(), own);
  end.receive(pdu18(0));
  EXPECT_EQ(end.sink.sdus,
            (std::vector<Delivered>{{.epoch = kEpoch, .count = 0, .sdu = bytes_of(0, 10)},
                                    {.epoch = kEpoch, .count = 1, .sdu = bytes_of(1, 10)},
                                    {.epoch = kEpoch, .count = 2, .sdu = bytes_of(2, 10)}}));
}

// The limit is one of blocks: the SDUs of one transport block count once.
TEST(PdcpDrbRx, SdusOfOneTransportBlockShareIt) {
  End end(setup(am_config()));
  const size_t own = end.small.free_blocks();
  Bytes block;
  for (uint32_t sn = 1; sn <= 300; ++sn) {
    const Bytes one = pdu18(sn);
    block.insert(block.end(), one.begin(), one.end());
  }
  {
    const BufferPtr tb = end.blocks.buffer(block);
    const rt::RtScope scope;
    for (uint32_t i = 0; i < 300; ++i) {
      end.drb().rx.on_sdu({.bearer = end.bearer(kEpoch),
                           .sdu = BufferView(tb, i * 13, 13).share(),
                           .barrier = false});
    }
  }
  EXPECT_EQ(end.small.free_blocks(), own);
  end.receive(pdu18(0));
  end.tick(1);
  ASSERT_EQ(end.sink.sdus.size(), 301U);
  EXPECT_EQ(end.sink.sdus[300].sdu, bytes_of(300, 10));
}

// No memory to wait any longer: what is missing is given up, what is there is not lost.
TEST(PdcpDrbRx, WithoutMemoryTheGapIsGivenUp) {
  End end(setup(am_config()));
  std::vector<BufferPtr> small = end.small.drain(), large = end.large.drain();
  for (uint32_t sn = 1; sn <= 128; ++sn) {
    end.receive(pdu18(sn));
  }
  EXPECT_TRUE(end.sink.sdus.empty());
  end.receive(pdu18(130));  // 129 is missing, too
  ASSERT_EQ(end.sink.sdus.size(), 129U);
  EXPECT_EQ(end.sink.sdus.front().count, 1U);
  EXPECT_EQ(end.sink.sdus.back().count, 130U);
  small.clear();
  end.receive(pdu18(0));
  end.receive(pdu18(129));
  end.receive(pdu18(132));
  end.receive(pdu18(131));
  EXPECT_EQ(end.sink.sdus.size(), 131U);
  EXPECT_EQ(end.sink.sdus.back().count, 132U);
  EXPECT_EQ(end.shared().held.size(), 0U);
}

// The copies have a limit, too: pkt_up is for the downlink first.
TEST(PdcpDrbRx, WithoutMoreCopiesTheGapIsGivenUp) {
  End::Setup start = setup(am_config());
  start.rx_copies = 10;
  End end(start);
  for (int round = 0; round < 2; ++round) {
    const uint32_t gap = end.sink.sdus.empty() ? 0 : end.sink.sdus.back().count + 1;
    const size_t before = end.sink.sdus.size();
    for (uint32_t i = 1; i <= 138; ++i) {
      end.receive(pdu18(gap + i));
    }
    EXPECT_EQ(end.sink.sdus.size(), before);
    end.receive(pdu18(gap + 139));
    EXPECT_EQ(end.sink.sdus.size(), before + 139);
  }
}

// The same if more SDUs wait than one call hands over: the new one stays, too, although neither the
// limit of the blocks nor a buffer for a copy allows it.
TEST(PdcpDrbRx, WithoutMemoryNoSduIsLost) {
  End end(setup(am_config()));
  const std::vector<BufferPtr> small = end.small.drain(), large = end.large.drain();
  {
    std::vector<BufferPtr> tbs;
    for (uint32_t i = 0; i < 512; ++i) {  // after 256 SDUs every block still has two
      if (i < 128) {
        tbs.push_back(end.blocks.buffer(Bytes(64)));
      }
      receive_from(end, tbs.at(i % 128), i / 128 * 16, pdu18(1 + i));
    }
  }
  EXPECT_TRUE(end.sink.sdus.empty());
  EXPECT_EQ(end.shared().held.size(), 128U);
  end.receive(pdu18(514));  // 0 and 513 are missing
  EXPECT_EQ(end.sink.sdus.size(), 256U);
  end.receive(pdu18(515));
  end.receive(pdu18(0));
  end.tick(1);
  Counts expected(514);
  std::iota(expected.begin(), expected.end() - 2, 1U);
  expected.at(512) = 514;
  expected.at(513) = 515;
  EXPECT_EQ(counts(end.sink), expected);
  EXPECT_EQ(end.shared().held.size(), 0U);
}

// A UE that sends every 256th SN takes a page for each. One receiver and 256 shared pages: 258.
TEST(PdcpDrbRx, WithoutPagesTheGapIsGivenUp) {
  End end(setup(am_config()));
  const BufferPtr tb = end.blocks.buffer(Bytes(size_t{258} * 13));
  for (uint32_t i = 1; i <= 258; ++i) {  // all of them in one block
    receive_from(end, tb, (i - 1) * 13, pdu18(i * 256));
  }
  EXPECT_TRUE(end.sink.sdus.empty());
  EXPECT_EQ(end.shared().held.size(), 1U);
  end.receive(pdu18(259 * 256));
  end.tick(1);
  ASSERT_EQ(end.sink.sdus.size(), 259U);
  for (uint32_t i = 1; i <= 259; ++i) {
    EXPECT_EQ(end.sink.sdus[i - 1].count, i * 256);
  }
  EXPECT_EQ(end.shared().held.size(), 0U);
  // All pages are back.
  for (uint32_t i = 260; i <= 517; ++i) {
    end.receive(pdu18(i * 256 % 262'144));
  }
  EXPECT_EQ(end.sink.sdus.size(), 259U);
}

// --- Work in one call ---------------------------------------------------------------------------

// Thousands of SDUs may wait for one that comes. They reach the sink in the order of COUNT, 256 in
// a call, and what comes meanwhile stays behind them.
TEST(PdcpDrbRx, ManySdusAreHandedOverInSmallSteps) {
  End end(setup(am_config()));
  for (uint32_t i = 0; i < 10; ++i) {
    receive_block(end, 1 + 300 * i, 300);
  }
  end.receive(pdu18(0));
  EXPECT_EQ(end.sink.sdus.size(), 257U);
  end.receive(pdu18(3001));
  EXPECT_EQ(end.sink.sdus.size(), 257U + 256);
  end.receive(pdu18(3003));
  EXPECT_EQ(end.sink.sdus.size(), 257U + 2 * 256);
  end.receive(pdu18(5));  // the sink does not have some after it, but it is a repetition
  end.receive(pdu18(2900));
  end.tick(1000);
  for (int calls = 0; end.sink.sdus.size() < 3002; ++calls) {
    ASSERT_LT(calls, 10);
    const size_t before = end.sink.sdus.size();
    end.tick(1001);
    EXPECT_LE(end.sink.sdus.size() - before, 256U);
  }
  Counts expected(3002);
  std::iota(expected.begin(), expected.end(), 0U);
  EXPECT_EQ(counts(end.sink), expected);
  end.receive(pdu18(3002));
  EXPECT_EQ(end.sink.sdus.size(), 3004U);
}

TEST(PdcpDrbRx, AnExpiryHandsOverInSmallSteps) {
  End end(setup(am_config()));
  receive_block(end, 1, 600);
  receive_block(end, 700, 300);
  end.tick(1000);
  end.tick(81'000);  // 0 is given up
  EXPECT_EQ(end.sink.sdus.size(), 256U);
  end.tick(161'000);  // ... and 601 to 699, while the sink still has to get others before them
  EXPECT_EQ(end.sink.sdus.size(), 512U);
  end.receive(pdu18(650));
  EXPECT_EQ(end.sink.sdus.size(), 768U);
  end.receive(pdu18(1000));
  end.tick(161'001);
  Counts expected(901);
  std::iota(expected.begin(), expected.begin() + 600, 1U);
  std::iota(expected.begin() + 600, expected.end(), 700U);
  EXPECT_EQ(counts(end.sink), expected);
}

// UM: the new epoch starts when the sink has all SDUs from before the barrier (4.5).
TEST(PdcpDrbRx, ManySdusOfAnOldUmEpochGoFirst) {
  End end(setup(um_config()));
  receive_block(end, 1, 900, 12);
  end.reestablish(2, SecurityConfig{});
  end.rx_barrier(2);
  EXPECT_EQ(end.sink.sdus.size(), 256U);
  EXPECT_EQ(end.drb().rx.active_epoch(), 1);
  end.receive(pdu(901, 12, bytes_of(901, 10)), 1);  // too late
  end.receive(pdu(0, 12, bytes_of(0, 10)), 2);      // too early
  EXPECT_EQ(end.sink.sdus.size(), 768U);
  end.tick(1);
  EXPECT_EQ(end.drb().rx.active_epoch(), 2);
  end.receive(pdu(0, 12, bytes_of(0, 10)), 2);
  ASSERT_EQ(end.sink.sdus.size(), 901U);
  EXPECT_EQ(end.sink.sdus[899].epoch, 1);
  EXPECT_EQ(end.sink.sdus[899].count, 900U);
  EXPECT_EQ(end.sink.sdus[900], (Delivered{.epoch = 2, .count = 0, .sdu = bytes_of(0, 10)}));
}

// COUNT may not get farther from what the sink has than an SN reaches. A UE that sends in order
// cannot come close to that.
TEST(PdcpDrbRx, AUeThatSkipsWholeWindowsLosesTheNewSdu) {
  End::Setup start = setup(um_config());
  start.config.t_reordering_ms = 0;
  End end(start);
  const auto receive = [&](uint32_t count) {
    end.receive(pdu(count % 4096, 12, bytes_of(count, 10)));
  };
  receive_block(end, 1, 1000, 12);
  receive_block(end, 1001, 899, 12);
  receive_block(end, 1901, 100, 12);
  end.tick(1);  // RX_DELIV = 1900, the sink has 256 SDUs
  end.tick(2);  // 2001, 512
  receive(4048);
  end.tick(3);           // 4049, 1024
  receive(1900 + 4096);  // has the SN and the place of an SDU that was given up
  receive(4050);
  for (uint64_t now = 4; now < 20; ++now) {
    end.tick(now);
  }
  Counts expected;
  expected.reserve(2001);
  for (uint32_t count = 1; count <= 2000; ++count) {
    if (count != 1900) {
      expected.push_back(count);
    }
  }
  expected.push_back(4048);
  expected.push_back(4050);
  EXPECT_EQ(counts(end.sink), expected);
}

TEST(PdcpDrbRx, ThePagesOfOthersAreNotTaken) {
  using pdcp::ReorderPages;
  ReorderPages pages(3, 4);  // 2 for each receiver and 4 for all
  std::vector<uint16_t> greedy;
  while (true) {
    const uint16_t page = pages.take(static_cast<uint32_t>(greedy.size()));
    if (page == ReorderPages::kNone) {
      break;
    }
    greedy.push_back(page);
  }
  EXPECT_EQ(greedy.size(), 6U);
  std::set<uint16_t> all(greedy.begin(), greedy.end());
  for (int receiver = 0; receiver < 2; ++receiver) {
    for (uint32_t held = 0; held < 2; ++held) {
      const uint16_t page = pages.take(held);
      EXPECT_NE(page, ReorderPages::kNone);
      all.insert(page);
    }
    EXPECT_EQ(pages.take(2), ReorderPages::kNone);
  }
  EXPECT_EQ(all.size(), 10U);
  pages.give(greedy.back(), 6);
  EXPECT_EQ(pages.take(2), greedy.back());
  EXPECT_EQ(pages.take(5), ReorderPages::kNone);
}

// --- Re-establishment --------------------------------------------------------------------------

TEST(PdcpDrbRx, PdusOfAnotherEpochAreDropped) {
  End end(setup(am_config()));
  end.receive(pdu18(0), 2);
  end.reestablish(2, SecurityConfig{});
  end.receive(pdu18(0), 2);  // the barrier comes first (9.5)
  EXPECT_TRUE(end.sink.sdus.empty());
  end.receive(pdu18(0), 1);
  end.rx_barrier(2);
  end.receive(pdu18(1), 1);
  end.receive(pdu18(1), 2);
  EXPECT_EQ(end.sink.sdus,
            (std::vector<Delivered>{{.epoch = 1, .count = 0, .sdu = bytes_of(0, 10)},
                                    {.epoch = 2, .count = 1, .sdu = bytes_of(1, 10)}}));
}

// ran-protocols.md 4.5: AM keeps what waits and its variables, UM delivers and starts at 0.
TEST(PdcpDrbRx, AmKeepsWhatWaitsAndUmDeliversIt) {
  for (const bool am : {true, false}) {
    PdcpConfig config = am ? am_config() : um_config();
    End end(setup(config));
    const auto receive = [&](uint32_t sn) {
      end.receive(pdu(sn, config.sn_bits, bytes_of(sn, 10)));
    };
    for (const uint32_t sn : {0U, 2U, 5U}) {
      receive(sn);
    }
    end.tick(1000);
    end.reestablish(2, SecurityConfig{});
    end.rx_barrier(2);
    if (am) {
      receive(2);  // sent again
      end.tick(80'999);
      EXPECT_EQ(counts(end.sink), (Counts{0}));
      end.tick(81'000);  // t-Reordering went on
      EXPECT_EQ(counts(end.sink), (Counts{0, 2}));
      EXPECT_EQ(end.sink.sdus.back().epoch, 2);
      receive(3);
      receive(4);
      EXPECT_EQ(counts(end.sink), (Counts{0, 2, 3, 4, 5}));
    } else {
      EXPECT_EQ(counts(end.sink), (Counts{0, 2, 5}));
      EXPECT_EQ(end.sink.sdus.back().epoch, 1);
      receive(0);
      EXPECT_EQ(end.sink.sdus.back(), (Delivered{.epoch = 2, .count = 0, .sdu = bytes_of(0, 10)}));
      end.tick(1'000'000);  // the timer of the old epoch has stopped and gives up nothing
      receive(2);
      EXPECT_EQ(end.sink.sdus.size(), 4U);
      receive(1);
      EXPECT_EQ(counts(end.sink), (Counts{0, 2, 5, 0, 1, 2}));
    }
  }
}

// 9.5: until its own barrier each direction keeps the old keys.
TEST(PdcpDrbRx, TheOldKeyIsGoodUntilTheBarrier) {
  const SecurityConfig a = security(NeaId::Nea2, NiaId::Nia2, true, 1),
                       b = security(NeaId::Nea1, NiaId::Nia1, true, 2),
                       c = security(NeaId::Nea2, NiaId::Nia1, true, 3);
  End::Setup sender = setup(am_config(), a);
  sender.side = PdcpSide::Ue;
  End ue(sender), gnb(setup(am_config(), a));
  ue.send(bytes_of(0, 10));
  ue.send(bytes_of(1, 10));
  const std::vector<Pdu> old = ue.take_all();
  gnb.reestablish(2, b);
  gnb.reestablish(3, c);
  gnb.tx_barrier(3);
  gnb.receive(old[0].bytes, 1);
  EXPECT_EQ(gnb.sink.sdus.size(), 1U);
  gnb.rx_barrier(3);
  gnb.rx_barrier(2);
  EXPECT_EQ(gnb.drb().rx.active_epoch(), 3);
  gnb.receive(old[1].bytes, 3);
  EXPECT_EQ(gnb.sink.failures, (Counts{1}));
  ue.reestablish(3, c);
  ue.tx_barrier(3);
  for (const Pdu& pdu : ue.take_all()) {
    gnb.receive(pdu.bytes, 3);
  }
  EXPECT_EQ(counts(gnb.sink), (Counts{0, 1}));
  EXPECT_EQ(gnb.sink.failures.size(), 1U);
}

// TS 38.323 4.3.1, 5.4.1: 9000 octets at most; what does not fit is not reported.
TEST(PdcpDrbRx, AStatusReportHasALimit) {
  End::Setup start = setup(am_config());
  start.config.status_report_required = true;
  End end(start);
  end.receive(pdu18(1));
  end.receive(pdu18(40));
  end.receive(pdu18(71'960));  // the last bit that fits: 8 * 8995
  end.receive(pdu18(71'961));
  end.reestablish(2, SecurityConfig{});
  end.tx_barrier(2);
  end.rx_barrier(2);
  EXPECT_EQ(end.pump(), 9000U);
  const std::vector<Pdu> pdus = end.take();
  ASSERT_EQ(pdus.size(), 1U);
  Bytes expected(9000, 0);
  expected.at(5) = 0x80;
  expected.at(5 + 39 / 8) = 0x01;
  expected.at(8999) = 0x01;
  EXPECT_EQ(pdus[0].bytes, expected);
}

// 5.1.3; 256 SDUs at most, as in every other call.
TEST(PdcpDrbRx, WhatWaitsIsDeliveredAtTheRelease) {
  End end(setup(am_config()));
  end.receive(pdu18(3));
  end.receive(pdu18(1));
  receive_block(end, 10, 300);
  {
    const rt::RtScope scope;
    end.drb().close();
    pdcp::Work work;
    EXPECT_TRUE(end.drb().drain(work, true));
  }
  ASSERT_EQ(end.sink.sdus.size(), 256U);
  EXPECT_EQ(end.sink.sdus[0].count, 1U);
  EXPECT_EQ(end.sink.sdus[1].count, 3U);
  EXPECT_EQ(end.sink.sdus[255].count, 263U);
  EXPECT_EQ(end.shared().held.size(), 0U);
}

}  // namespace
}  // namespace gstack::ran::test
