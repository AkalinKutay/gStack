// The gNB's entity against the UE's, over an RLC that behaves as ran-protocols.md 9.5 says.

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

#include "tests/ran/pdcp/support.h"

namespace gstack::ran::test {
namespace {

// One direction: AM loses nothing but delivers in any order; a re-establishment drops what was not
// delivered.
class Link {
 public:
  Link(End& from, End& to, std::mt19937_64& random) : from_(from), to_(to), random_(random) {}

  // The SDUs the sender has put into its ring come to RLC.
  void collect() {
    for (Pdu& pdu : from_.take()) {
      check_reuse(pdu);
      waiting_.push_back({.pdu = std::move(pdu), .delivered = false});
    }
    from_.fill(0);
  }
  // Some of them reach the peer.
  void deliver(size_t n) {
    for (size_t i = 0; i < n && !waiting_.empty(); ++i) {
      const size_t range = std::min<size_t>(waiting_.size(), 40);
      Sdu& sdu = waiting_[random_() % range];
      if (!sdu.delivered) {
        sdu.delivered = true;
        to_.receive(sdu.pdu.bytes, sdu.pdu.epoch);
      }
      confirm();
    }
  }
  void deliver_all() {
    for (Sdu& sdu : waiting_) {
      if (!sdu.delivered) {
        sdu.delivered = true;
        to_.receive(sdu.pdu.bytes, sdu.pdu.epoch);
      }
    }
    confirm();
  }
  // RLC starts anew: what was not delivered is lost. The peer has some SDUs the sender does not
  // know about, because they came out of order or the STATUS PDU was lost.
  void reestablish() { waiting_.clear(); }

  std::map<std::tuple<uint16_t, uint32_t>, Bytes> sent;  // by epoch and SN, within the window

 private:
  struct Sdu {
    Pdu pdu;
    bool delivered;
  };
  void confirm() {
    std::optional<uint32_t> last;
    while (!waiting_.empty() && waiting_.front().delivered) {
      last = waiting_.front().pdu.sn;
      waiting_.erase(waiting_.begin());
    }
    if (last && random_() % 4 != 0) {  // or the report comes with the next one
      from_.delivered(*last);
    }
  }
  // TS 38.331 V17.18.0 5.3.1.2: with one key a COUNT protects one content. (The runs are short, so
  // the SN stands for COUNT.)
  void check_reuse(const Pdu& pdu) {
    if ((pdu.bytes[0] & 0x80) == 0) {
      return;
    }
    const auto [it, first] = sent.emplace(std::tuple{pdu.epoch, pdu.sn}, pdu.bytes);
    ASSERT_TRUE(first || it->second == pdu.bytes) << "epoch " << pdu.epoch << " SN " << pdu.sn;
  }

  End& from_;
  End& to_;
  std::mt19937_64& random_;
  std::vector<Sdu> waiting_;
};

SecurityConfig keys_of(uint16_t epoch) {
  constexpr std::pair<NeaId, NiaId> kAlgorithms[] = {
      {NeaId::Nea2, NiaId::Nia2}, {NeaId::Nea1, NiaId::Nia1}, {NeaId::Nea0, NiaId::Nia2}};
  const auto [nea, nia] = kAlgorithms[epoch % 3];
  return security(nea, nia, true, static_cast<uint8_t>(epoch));
}

struct Case {
  PdcpConfig config;
  uint64_t seed;
};

void run(const Case& test) {
  std::mt19937_64 random(test.seed);
  End::Setup setup;
  setup.config = test.config;
  setup.security = keys_of(kEpoch);
  setup.config.discard_ms = kInf16;
  setup.config.t_reordering_ms = kInf16;
  End gnb(setup);
  setup.side = PdcpSide::Ue;
  End ue(setup);
  Link downlink(gnb, ue, random), uplink(ue, gnb, random);
  uint32_t sent_dl = 0, sent_ul = 0;
  uint16_t epoch = kEpoch;

  const auto exchange = [&](End& end, Link& link) {
    end.pump(static_cast<uint32_t>(random() % 6000));
    link.collect();
    link.deliver(random() % 30);
  };
  for (int event = 0; event < 60; ++event) {
    for (int round = 0; round < 5; ++round) {
      for (uint64_t i = random() % 12; i > 0; --i) {
        gnb.send(bytes_of(sent_dl, 5 + sent_dl % 90));
        ++sent_dl;
      }
      for (uint64_t i = random() % 12; i > 0; --i) {
        ue.send(bytes_of(sent_ul, 5 + sent_ul % 70));
        ++sent_ul;
      }
      exchange(gnb, downlink);
      exchange(ue, uplink);
    }
    // One command, or a refresh that a re-establishment makes void.
    const int commands = 1 + static_cast<int>(random() % 2);
    for (int i = 0; i < commands; ++i) {
      ++epoch;
      gnb.reestablish(epoch, keys_of(epoch));
      // The gNB goes on with the old keys until the barrier.
      gnb.pump();
      downlink.collect();
      exchange(ue, uplink);
      downlink.deliver(random() % 10);
    }
    downlink.reestablish();
    uplink.reestablish();
    ue.reestablish(epoch, keys_of(epoch));
    ue.rx_barrier(epoch);
    ue.tx_barrier(epoch);
    // The two barriers of the gNB come in different rings.
    const bool rx_first = random() % 2 == 0;
    rx_first ? gnb.rx_barrier(epoch) : gnb.tx_barrier(epoch);
    gnb.pump(static_cast<uint32_t>(random() % 2000));
    downlink.collect();
    rx_first ? gnb.tx_barrier(epoch) : gnb.rx_barrier(epoch);
  }
  size_t written = 0;
  do {
    written = gnb.pump_all() + ue.pump_all();
    downlink.collect();
    uplink.collect();
    downlink.deliver_all();
    uplink.deliver_all();
  } while (written != 0);
  EXPECT_TRUE(gnb.sink.failures.empty());
  EXPECT_TRUE(ue.sink.failures.empty());
  EXPECT_FALSE(testing::Test::HasFatalFailure());

  const auto check = [&](const Sink& sink, uint32_t total, uint32_t growth) {
    if (test.config.rlc_am) {  // nothing lost, nothing twice, everything in order
      ASSERT_EQ(sink.sdus.size(), total);
      for (uint32_t i = 0; i < total; ++i) {
        ASSERT_EQ(sink.sdus[i].count, i);
        ASSERT_EQ(sink.sdus[i].sdu, bytes_of(i, 5 + i % growth));
      }
    } else {  // in order, without repetition
      EXPECT_GT(sink.sdus.size(), total / 2);
      uint32_t last = 0;
      for (size_t i = 0; i < sink.sdus.size(); ++i) {
        const Bytes& sdu = sink.sdus[i].sdu;
        const uint32_t number =
            uint32_t{sdu[0]} << 24 | uint32_t{sdu[1]} << 16 | uint32_t{sdu[2]} << 8 | sdu[3];
        ASSERT_TRUE(i == 0 || number > last) << number << " after " << last;
        ASSERT_EQ(sdu, bytes_of(number, 5 + number % growth));
        last = number;
      }
    }
  };
  check(ue.sink, sent_dl, 90);
  check(gnb.sink, sent_ul, 70);
}

TEST(PdcpLink, AmLosesAndRepeatsNothing) {
  for (uint64_t seed = 1; seed <= 12 / kFewer; ++seed) {
    PdcpConfig config = am_config();
    config.sdap_ul_header = seed % 2 == 0;
    config.sdap_dl_header = seed % 3 == 0;
    config.status_report_required = seed % 4 < 2;
    run({.config = config, .seed = seed});
    ASSERT_FALSE(HasFailure()) << "seed " << seed;
  }
}

TEST(PdcpLink, UmStartsAnewWithoutRepetition) {
  for (uint64_t seed = 101; seed <= 106; ++seed) {
    run({.config = um_config(), .seed = seed});
    ASSERT_FALSE(HasFailure()) << "seed " << seed;
  }
}

}  // namespace
}  // namespace gstack::ran::test
