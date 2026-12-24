// Expected octets are derived by hand from the figures of TS 37.324 V17.0.0 6.2.2 and 6.2.3.

#include "ran/sdap/sdap.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include "common/buffer/pool.h"
#include "common/metrics/metrics.h"
#include "common/rt/guard.h"
#include "tests/common/rt_guard/require.h"

namespace gstack::ran {
namespace {

GSTACK_REQUIRE_RT_GUARD();

using Bytes = std::vector<uint8_t>;

constexpr UeKey kUe{UeIndex{3}, 7};
constexpr PduSessionId kInternet = 1, kIms = 2;
constexpr uint32_t kHeadroom = 128;

constexpr uint64_t bit(Qfi qfi) { return uint64_t{1} << qfi; }

constexpr SdapConfig kDefault{
    .default_drb = true, .ul_header = true, .dl_header = false, .qfi_mask = bit(9)};
constexpr SdapConfig kVoice{
    .default_drb = false, .ul_header = false, .dl_header = false, .qfi_mask = bit(1)};

uint64_t dropped(const char* why) { return metrics::counter("sdap_rx_dropped", why).value(); }
uint64_t end_markers() { return metrics::counter("sdap_rx_end_markers").value(); }

class SdapTest : public testing::Test {
 protected:
  SdapTest() : memory_(BufferPool::required_bytes(kBlock, 2)) {
    pool_ = std::move(BufferPool::create("test", kBlock, 2, memory_)).value();
    pool_->bind_owner();
  }

  BufferPtr buffer(const Bytes& bytes, uint32_t headroom = kHeadroom) {
    BufferPtr out = pool_->try_acquire();
    out.set_window(headroom, static_cast<uint32_t>(bytes.size()));
    std::copy(bytes.begin(), bytes.end(), out.bytes().begin());
    return out;
  }
  static Bytes read(const BufferPtr& buffer) {
    return {buffer.bytes().begin(), buffer.bytes().end()};
  }

  void set(PduSessionId session, DrbId drb, const SdapConfig& config, UeKey ue = kUe) {
    const rt::RtScope scope;
    sdap_->set_drb(ue, session, drb, config);
  }
  void remove(PduSessionId session, DrbId drb, UeKey ue = kUe) {
    const rt::RtScope scope;
    sdap_->remove_drb(ue, session, drb);
  }
  DrbId dl(PduSessionId session, Qfi qfi, UeKey ue = kUe) {
    BufferPtr sdu = buffer({0x45, 0x00});
    const rt::RtScope scope;
    return sdap_->map_dl(ue, session, qfi, sdu);
  }
  struct Ul {
    std::optional<Qfi> qfi;
    Bytes bytes;  // afterwards
  };
  Ul ul(PduSessionId session, DrbId drb, const Bytes& pdu, UeKey ue = kUe) {
    BufferPtr sdu = buffer(pdu);
    Ul out;
    {
      const rt::RtScope scope;
      out.qfi = sdap_->map_ul(ue, session, drb, sdu);
    }
    out.bytes = read(sdu);
    return out;
  }

  static constexpr uint32_t kBlock = 256;
  AlignedVector<std::byte> memory_;
  std::unique_ptr<BufferPool> pool_;
  std::unique_ptr<ISdap> sdap_ = make_sdap();
};

// --- Uplink

TEST_F(SdapTest, CutsTheUlHeaderOff) {
  set(kInternet, 1, kDefault);
  // D/C = 1, R = 0, QFI = 9
  const Ul data = ul(kInternet, 1, {0x89, 0x45, 0x00});
  EXPECT_EQ(data.qfi, 9);
  EXPECT_EQ(data.bytes, (Bytes{0x45, 0x00}));
  // The receiver ignores R (6.3.5).
  EXPECT_EQ(ul(kInternet, 1, {0xC9, 0x45}).qfi, 9);
}

// Every first octet, on a DRB with the flows 0, 9 and 63.
TEST_F(SdapTest, ReadsEveryUlHeader) {
  SdapConfig config = kDefault;
  config.qfi_mask = bit(0) | bit(9) | bit(63);
  set(kInternet, 1, config);
  for (int octet = 0; octet < 256; ++octet) {
    const bool data = octet >= 128;
    const int flow = octet % 64;
    const bool carried = flow == 0 || flow == 9 || flow == 63;
    const uint64_t markers = end_markers(), other_flow = dropped("qfi");
    const auto first = static_cast<uint8_t>(octet);
    const Ul result = ul(kInternet, 1, {first, 0x45});
    if (data && carried) {
      EXPECT_EQ(result.qfi, flow);
      EXPECT_EQ(result.bytes, Bytes{0x45});
    } else {
      EXPECT_EQ(result.qfi, std::nullopt) << octet;
      EXPECT_EQ(result.bytes, (Bytes{first, 0x45}));
    }
    EXPECT_EQ(end_markers() - markers, data ? 0 : 1) << octet;
    EXPECT_EQ(dropped("qfi") - other_flow, data && !carried ? 1 : 0) << octet;
  }
}

TEST_F(SdapTest, DropsAnEndMarkerForAnyFlow) {
  set(kInternet, 1, kDefault);
  const uint64_t before = end_markers();
  EXPECT_EQ(ul(kInternet, 1, {0x09}).qfi, std::nullopt);
  EXPECT_EQ(ul(kInternet, 1, {0x05}).qfi, std::nullopt);  // was on the default DRB without a rule
  EXPECT_EQ(end_markers() - before, 2U);
}

TEST_F(SdapTest, DropsAPduWithoutData) {
  set(kInternet, 1, kDefault);
  set(kInternet, 2, kVoice);
  const uint64_t before = dropped("malformed");
  EXPECT_EQ(ul(kInternet, 1, {}).qfi, std::nullopt);
  EXPECT_EQ(ul(kInternet, 1, {0x89}).qfi, std::nullopt);
  EXPECT_EQ(ul(kInternet, 2, {}).qfi, std::nullopt);
  EXPECT_EQ(dropped("malformed") - before, 3U);
}

TEST_F(SdapTest, KnowsTheFlowWithoutAUlHeader) {
  set(kInternet, 1, kDefault);
  set(kInternet, 2, kVoice);
  const Ul voice = ul(kInternet, 2, {0x09});  // an end marker, were there a header
  EXPECT_EQ(voice.qfi, 1);
  EXPECT_EQ(voice.bytes, Bytes{0x09});

  SdapConfig highest = kVoice;
  highest.qfi_mask = bit(63);
  set(kInternet, 3, highest);
  EXPECT_EQ(ul(kInternet, 3, {0x45}).qfi, 63);
}

TEST_F(SdapTest, DropsUlDataWithoutADrb) {
  set(kInternet, 1, kDefault);
  const uint64_t before = dropped("no_drb");
  EXPECT_EQ(ul(kInternet, 2, {0x89, 0x45}).qfi, std::nullopt);
  EXPECT_EQ(ul(kIms, 1, {0x89, 0x45}).qfi, std::nullopt);
  EXPECT_EQ(ul(kInternet, 255, {0x89, 0x45}).qfi, std::nullopt);
  EXPECT_EQ(ul(kInternet, 1, {0x89, 0x45}, {kUe.index, 8}).qfi, std::nullopt);
  EXPECT_EQ(ul(kInternet, 1, {0x89, 0x45}, kNoUe).qfi, std::nullopt);
  EXPECT_EQ(dropped("no_drb") - before, 5U);
}

// --- Downlink

TEST_F(SdapTest, MapsAFlowToItsDrbAndTheRestToTheDefaultDrb) {
  set(kInternet, 1, kDefault);
  set(kInternet, 2, kVoice);
  EXPECT_EQ(dl(kInternet, 9), 1);
  EXPECT_EQ(dl(kInternet, 1), 2);
  EXPECT_EQ(dl(kInternet, 0), 1);
  EXPECT_EQ(dl(kInternet, 63), 1);
}

TEST_F(SdapTest, LeavesAnSduAloneWithoutADlHeader) {
  set(kInternet, 1, kDefault);
  BufferPtr sdu = buffer({0x45, 0x00}, 0);
  EXPECT_EQ(sdap_->map_dl(kUe, kInternet, 9, sdu), 1);
  EXPECT_EQ(read(sdu), (Bytes{0x45, 0x00}));
}

// RDI = 0, RQI = 0, then the QFI of the packet, also if the default DRB takes it.
TEST_F(SdapTest, WritesTheDlHeaderInFront) {
  SdapConfig config = kDefault;
  config.dl_header = true;
  config.qfi_mask = bit(9) | bit(63);
  set(kInternet, 1, config);
  for (const Qfi qfi : {Qfi{9}, Qfi{63}, Qfi{5}, Qfi{0}}) {
    BufferPtr sdu = buffer({0x45, 0x00, 0x01}, 4);
    const uint8_t* const data = sdu.bytes().data();
    {
      const rt::RtScope scope;
      EXPECT_EQ(sdap_->map_dl(kUe, kInternet, qfi, sdu), 1);
    }
    EXPECT_EQ(read(sdu), (Bytes{qfi, 0x45, 0x00, 0x01}));
    EXPECT_EQ(sdu.bytes().data() + 1, data);  // nothing was moved
  }
}

TEST_F(SdapTest, FindsNoDrbForAnUnknownSession) {
  SdapConfig config = kDefault;
  config.dl_header = true;
  set(kInternet, 1, config);
  EXPECT_EQ(dl(kIms, 9), 0);
  EXPECT_EQ(dl(kInternet, 9, {kUe.index, 8}), 0);
  EXPECT_EQ(dl(kInternet, 9, {UeIndex{4}, 7}), 0);
  EXPECT_EQ(dl(kInternet, 9, kNoUe), 0);
  BufferPtr sdu = buffer({0x45});
  EXPECT_EQ(sdap_->map_dl(kUe, kIms, 9, sdu), 0);
  EXPECT_EQ(read(sdu), Bytes{0x45});
}

TEST_F(SdapTest, FindsNoDrbWithoutADefaultDrb) {
  set(kInternet, 2, kVoice);
  EXPECT_EQ(dl(kInternet, 1), 2);
  EXPECT_EQ(dl(kInternet, 9), 0);
}

// --- Sessions, UEs and changes

// The key of a flow is (PDU session, QFI) (ran-protocols.md 6.8.1).
TEST_F(SdapTest, KeepsSessionsAndUesApart) {
  constexpr UeKey kOther{UeIndex{31}, 1};
  set(kInternet, 1, kDefault);
  set(kIms, 2, kDefault);
  set(kInternet, 4, kDefault, kOther);
  EXPECT_EQ(dl(kInternet, 9), 1);
  EXPECT_EQ(dl(kIms, 9), 2);
  EXPECT_EQ(dl(kInternet, 9, kOther), 4);
  remove(kInternet, 1);
  EXPECT_EQ(dl(kInternet, 9), 0);
  EXPECT_EQ(dl(kIms, 9), 2);
  EXPECT_EQ(ul(kIms, 2, {0x89, 0x45}).qfi, 9);
  EXPECT_EQ(dl(kInternet, 9, kOther), 4);
}

TEST_F(SdapTest, GivesAFlowBackToTheDefaultDrb) {
  set(kInternet, 1, kDefault);
  set(kInternet, 2, kVoice);
  remove(kIms, 2);  // of another session
  EXPECT_EQ(dl(kInternet, 1), 2);
  remove(kInternet, 2);
  EXPECT_EQ(dl(kInternet, 1), 1);
  EXPECT_EQ(ul(kInternet, 2, {0x45}).qfi, std::nullopt);
  remove(kInternet, 2);  // again
  EXPECT_EQ(dl(kInternet, 9), 1);
}

// A flow moves from DRB 1 to DRB 2; ran-cp may change either of them first.
TEST_F(SdapTest, MovesAFlow) {
  SdapConfig both = kDefault;
  both.qfi_mask = bit(9) | bit(5);
  SdapConfig second = kDefault;
  second.default_drb = false;
  second.qfi_mask = bit(5);

  set(kInternet, 1, both);
  set(kInternet, 2, second);
  EXPECT_EQ(dl(kInternet, 5), 2);
  EXPECT_EQ(ul(kInternet, 1, {0x85, 0x45}).qfi, 5);  // still on its way
  EXPECT_EQ(ul(kInternet, 2, {0x85, 0x45}).qfi, 5);
  set(kInternet, 1, kDefault);
  EXPECT_EQ(dl(kInternet, 5), 2);
  EXPECT_EQ(ul(kInternet, 1, {0x85, 0x45}).qfi, std::nullopt);

  remove(kInternet, 2);
  set(kInternet, 1, both);
  EXPECT_EQ(dl(kInternet, 5), 1);
  set(kInternet, 1, kDefault);
  set(kInternet, 2, second);
  EXPECT_EQ(dl(kInternet, 5), 2);
  EXPECT_EQ(dl(kInternet, 9), 1);
}

TEST_F(SdapTest, ForgetsTheDefaultDrb) {
  set(kInternet, 1, kDefault);
  set(kInternet, 2, kVoice);
  SdapConfig no_default = kDefault;
  no_default.default_drb = false;
  set(kInternet, 1, no_default);
  EXPECT_EQ(dl(kInternet, 9), 1);
  EXPECT_EQ(dl(kInternet, 5), 0);
  set(kInternet, 1, kDefault);
  EXPECT_EQ(dl(kInternet, 5), 1);
  remove(kInternet, 1);
  EXPECT_EQ(dl(kInternet, 5), 0);
  EXPECT_EQ(dl(kInternet, 1), 2);
}

TEST_F(SdapTest, ServesAsManySessionsAsAUeHasDrbs) {
  for (int round = 0; round < 2; ++round) {
    const UeKey ue{kUe.index, static_cast<uint16_t>(round)};
    for (uint8_t i = 1; i <= kMaxDrb; ++i) {
      set(i, static_cast<DrbId>(2 * i), kDefault, ue);  // up to DRB 32
    }
    for (uint8_t i = 1; i <= kMaxDrb; ++i) {
      EXPECT_EQ(dl(i, 9, ue), 2 * i);
      EXPECT_EQ(ul(i, static_cast<DrbId>(2 * i), {0x89, 0x45}, ue).qfi, 9);
    }
    for (uint8_t i = 1; i <= kMaxDrb; ++i) {
      remove(i, static_cast<DrbId>(2 * i), ue);
      EXPECT_EQ(dl(i, 9, ue), 0);
    }
  }
}

using SdapDeathTest = SdapTest;

TEST_F(SdapDeathTest, RejectsWhatRanCpNeverSends) {
  set(kInternet, 1, kDefault);
  SdapConfig config = kDefault;
  config.dl_header = true;
  EXPECT_DEATH(sdap_->set_drb(kUe, kInternet, 1, config), "do not change");
  EXPECT_DEATH(sdap_->set_drb(kUe, kIms, 1, kDefault), "do not change");
  set(kInternet, 3, kVoice);
  config = kVoice;
  config.ul_header = true;
  EXPECT_DEATH(sdap_->set_drb(kUe, kInternet, 3, config), "do not change");
  config = kDefault;
  config.ul_header = false;
  EXPECT_DEATH(sdap_->set_drb(kUe, kInternet, 4, config), "the default DRB has the UL header");
  config = kVoice;
  config.qfi_mask = bit(1) | bit(2);
  EXPECT_DEATH(sdap_->set_drb(kUe, kInternet, 2, config), "exactly one flow");
  EXPECT_DEATH(sdap_->set_drb({kUe.index, 8}, kInternet, 1, kDefault), "was not removed");
  EXPECT_DEATH(sdap_->set_drb(kUe, kInternet, 0, kDefault), "drb >= 1");
  EXPECT_DEATH(sdap_->set_drb(kUe, kInternet, 33, kDefault), "drb < kDrbIds");
  EXPECT_DEATH(sdap_->set_drb(kNoUe, kInternet, 1, kDefault), "kMaxUe");
}

}  // namespace
}  // namespace gstack::ran
