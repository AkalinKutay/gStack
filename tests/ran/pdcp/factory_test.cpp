#include <gtest/gtest.h>

#include <memory>
#include <span>
#include <utility>
#include <vector>

#include "common/metrics/metrics.h"
#include "tests/ran/pdcp/support.h"

namespace gstack::ran::test {
namespace {

class NoCompressor final : public IHeaderCompressor {
 public:
  size_t compress(std::span<const uint8_t>, std::span<uint8_t>) noexcept override { return 0; }
  size_t decompress(std::span<const uint8_t>, std::span<uint8_t>,
                    IFeedbackSink&) noexcept override {
    return 0;
  }
  void on_feedback(std::span<const uint8_t>) noexcept override {}
  void reset() noexcept override {}
};

class OneCompressor final : public ICompressorSource {
 public:
  IHeaderCompressor* open(const PdcpConfig& config) noexcept override {
    max_cid = config.rohc_max_cid;
    return in_use ? nullptr : (in_use = true, &compressor);
  }
  void close(IHeaderCompressor* closed) noexcept override {
    GSTACK_ASSERT(in_use && closed == &compressor);
    in_use = false;
  }

  NoCompressor compressor;
  bool in_use = false;
  uint8_t max_cid = 0;
};

class PdcpFactory : public testing::Test {
 protected:
  std::unique_ptr<IDrbPdcpFactory> make(ICompressorSource* compressors = nullptr) {
    return make_drb_pdcp_factory(
        PdcpSide::Gnb,
        {.out = *ring_, .packets = *small_, .large_packets = *large_, .compressors = compressors},
        {.drbs = 3, .tx_sdus = 100});
  }
  static BearerId bearer(DrbId drb) { return {.ue = kUe, .lcid = drb_lcid(drb), .epoch = 1}; }

  Pool small_{2304, 100}, large_{9344, 2};
  std::unique_ptr<DlSduRing> ring_ = std::make_unique<DlSduRing>();
  Sink sink_;
};
using PdcpFactoryDeathTest = PdcpFactory;

TEST_F(PdcpFactory, OpensAsManyDrbsAsItHas) {
  const std::unique_ptr<IDrbPdcpFactory> factory = make();
  std::vector<DrbPdcp> drbs;
  const rt::RtScope scope;
  {
    const rt::RtExemption exempt;
    drbs.reserve(3);
  }
  for (const DrbId drb : {DrbId{1}, DrbId{2}, DrbId{29}}) {
    drbs.push_back(factory->open(bearer(drb), am_config(), SecurityConfig{}, sink_));
    ASSERT_NE(drbs.back().tx, nullptr);
    ASSERT_NE(drbs.back().rx, nullptr);
    EXPECT_EQ(drbs.back().tx->active_epoch(), 1);
    EXPECT_EQ(drbs.back().rx->active_epoch(), 1);
  }
  const DrbPdcp none = factory->open(bearer(4), am_config(), SecurityConfig{}, sink_);
  EXPECT_EQ(none.tx, nullptr);
  EXPECT_EQ(none.rx, nullptr);
  factory->close(drbs[1]);
  const DrbPdcp again = factory->open(bearer(4), um_config(), SecurityConfig{}, sink_);
  EXPECT_EQ(again.tx, drbs[1].tx);
}

// A DRB that is opened in the place of another one has nothing of it.
TEST_F(PdcpFactory, ANewDrbStartsFromTheBeginning) {
  const std::unique_ptr<IDrbPdcpFactory> factory = make();
  DrbPdcp drb = factory->open(bearer(1), am_config(), SecurityConfig{}, sink_);
  const auto send = [&] {
    BufferPtr sdu = small_.buffer(bytes_of(1, 10), 16);
    drb.tx->on_sdu(std::move(sdu), 0);
  };
  const auto sent = [&] {
    std::vector<uint32_t> sns;
    drb.tx->pump(UINT32_MAX);
    for (RlcSdu sdu{}; ring_->try_pop(sdu);) {
      BufferPtr::adopt(sdu.sdu);
      sns.push_back(sdu.pdcp_sn);
    }
    return sns;
  };
  send();
  send();
  EXPECT_EQ(sent(), (std::vector<uint32_t>{0, 1}));
  send();
  drb.tx->on_status({.type = RlcStatus::Type::TxFill, .bearer = bearer(1), .value = 100'000});
  drb.tx->reestablish(2, SecurityConfig{});
  drb.rx->reestablish(2, SecurityConfig{});
  drb.rx->on_sdu({.bearer = bearer(1),
                  .sdu = small_.buffer(Bytes{0x80, 0, 5, 1}).release(),
                  .barrier = false});
  factory->close(drb);
  EXPECT_EQ(sink_.sdus.size(), 1U);
  EXPECT_EQ(small_.free_blocks(), 100U);

  drb = factory->open(bearer(1), am_config(), SecurityConfig{}, sink_);
  send();
  EXPECT_EQ(sent(), (std::vector<uint32_t>{0}));
  drb.rx->on_sdu({.bearer = bearer(1),
                  .sdu = small_.buffer(Bytes{0x80, 0, 0, 1}).release(),
                  .barrier = false});
  EXPECT_EQ(sink_.sdus.back().count, 0U);
}

// close() ends soon, too. What it leaves goes back in the calls for other DRBs.
TEST_F(PdcpFactory, AClosedDrbGoesInSmallSteps) {
  constexpr size_t kSdus = 5000;
  Pool small(256, uint32_t{2 * kSdus});
  const std::unique_ptr<IDrbPdcpFactory> factory = make_drb_pdcp_factory(
      PdcpSide::Gnb, {.out = *ring_, .packets = *small, .large_packets = *large_},
      {.drbs = 2, .tx_sdus = 2 * kSdus});
  const auto open = [&](DrbId drb) {
    return factory->open(bearer(drb), am_config(), SecurityConfig{}, sink_);
  };
  const DrbPdcp other = open(1);
  DrbPdcp drb = open(2);
  const auto fill = [&] {
    for (uint32_t i = 0; i < kSdus; ++i) {
      drb.tx->on_sdu(small.buffer(bytes_of(i, 4), 16), 0);
    }
  };
  const auto close = [&] {
    const rt::RtScope scope;
    factory->close(drb);
  };
  fill();
  close();
  const size_t left = 2 * kSdus - small.free_blocks();
  EXPECT_GT(left, kSdus - 2000);
  uint64_t ticks = 0;
  while (small.free_blocks() < 2 * kSdus) {
    const rt::RtScope scope;
    other.rx->tick(++ticks);
    ASSERT_LT(ticks, 10U);
  }
  EXPECT_GE(ticks, 2U);

  // Without another DRB whose calls could do it, open() does the rest.
  drb = open(2);
  fill();
  close();
  {
    const rt::RtScope scope;
    drb = factory->open(bearer(3), um_config(), SecurityConfig{}, sink_);
  }
  ASSERT_NE(drb.tx, nullptr);
  EXPECT_EQ(small.free_blocks(), 2 * kSdus);
  EXPECT_EQ(open(4).tx, nullptr);
}

TEST_F(PdcpFactory, RightsLeftAtTheEndAreGivenBack) {
  {
    const std::unique_ptr<IDrbPdcpFactory> factory = make();
    const DrbPdcp drb = factory->open(bearer(1), am_config(), SecurityConfig{}, sink_);
    drb.tx->on_sdu(small_.buffer(bytes_of(1, 10), 16), 0);
    drb.rx->on_sdu({.bearer = bearer(1),
                    .sdu = small_.buffer(Bytes{0x80, 0, 5, 1}).release(),
                    .barrier = false});
  }
  EXPECT_EQ(small_.free_blocks(), 100U);
}

TEST_F(PdcpFactory, RohcDrbsGetACompressor) {
  OneCompressor source;
  const std::unique_ptr<IDrbPdcpFactory> factory = make(&source);
  PdcpConfig config = um_config();
  const DrbPdcp plain = factory->open(bearer(1), config, SecurityConfig{}, sink_);
  EXPECT_FALSE(source.in_use);
  config.rohc_max_cid = 5;
  const DrbPdcp voice = factory->open(bearer(2), config, SecurityConfig{}, sink_);
  ASSERT_NE(voice.tx, nullptr);
  EXPECT_TRUE(source.in_use);
  EXPECT_EQ(source.max_cid, 5);
  EXPECT_EQ(factory->open(bearer(3), config, SecurityConfig{}, sink_).tx, nullptr);
  factory->close(plain);
  EXPECT_TRUE(source.in_use);
  factory->close(voice);
  EXPECT_FALSE(source.in_use);
}

TEST_F(PdcpFactoryDeathTest, Misuse) {
  const std::unique_ptr<IDrbPdcpFactory> factory = make();
  PdcpConfig config = um_config();
  config.rohc_max_cid = 5;
  EXPECT_DEATH(factory->open(bearer(1), config, SecurityConfig{}, sink_), "no ROHC");
  config = am_config();
  config.sn_bits = 13;
  EXPECT_DEATH(factory->open(bearer(1), config, SecurityConfig{}, sink_), "sn_bits");
  EXPECT_DEATH(
      factory->open({.ue = kUe, .lcid = 2, .epoch = 1}, am_config(), SecurityConfig{}, sink_),
      "lcid");
  const DrbPdcp drb = factory->open(bearer(1), am_config(), SecurityConfig{}, sink_);
  factory->close(drb);
  EXPECT_DEATH(factory->close(drb), "not open");
}

// The names that the metrics thread writes (platform.md 4.5).
TEST_F(PdcpFactory, DropsAreCounted) {
  const std::unique_ptr<IDrbPdcpFactory> factory = make();
  const auto value = [](const char* name, const char* label) {
    return metrics::counter(name, label).value();
  };
  const DrbPdcp drb =
      factory->open(bearer(1), am_config(), security(NeaId::Nea2, NiaId::Nia2, true, 1), sink_);
  const uint64_t integrity = value("pdcp_rx_dropped", "integrity"),
                 stale = value("pdcp_rx_dropped", "stale"),
                 malformed = value("pdcp_rx_dropped", "malformed"),
                 bad_size = value("pdcp_tx_dropped", "bad_size"),
                 ue = value("ue_pdcp_rx_dropped", "integrity");
  const auto receive = [&](const Bytes& pdu, uint16_t epoch) {
    BearerId from = bearer(1);
    from.epoch = epoch;
    drb.rx->on_sdu({.bearer = from, .sdu = small_.buffer(pdu).release(), .barrier = false});
  };
  receive(Bytes(20, 0x80), 1);
  receive(Bytes(20, 0x80), 9);
  receive(Bytes(20, 0x70), 1);
  drb.tx->on_sdu(small_.buffer(Bytes{}, 16), 0);
  EXPECT_EQ(value("pdcp_rx_dropped", "integrity"), integrity + 1);
  EXPECT_EQ(value("pdcp_rx_dropped", "stale"), stale + 1);
  EXPECT_EQ(value("pdcp_rx_dropped", "malformed"), malformed + 1);
  EXPECT_EQ(value("pdcp_tx_dropped", "bad_size"), bad_size + 1);
  EXPECT_EQ(value("ue_pdcp_rx_dropped", "integrity"), ue);
}

}  // namespace
}  // namespace gstack::ran::test
