// PDUs built here with OpenSSL, octet by octet as TS 38.323 V17.5.0 6.2.2, 5.8 and 5.9 and
// TS 33.401 V17.7.0 B.1.3 and B.2.3 say, against the PDUs of the entities. NEA1 and NIA1, which
// OpenSSL does not have, are checked with the standard's vectors in protection_test.cpp.

#include <gtest/gtest.h>
#include <openssl/evp.h>

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <random>
#include <span>
#include <vector>

#include "tests/common/rt_guard/require.h"
#include "tests/ran/pdcp/support.h"

GSTACK_REQUIRE_RT_GUARD();

namespace gstack::ran::test {
namespace {

using Key = std::array<uint8_t, 16>;

struct Reference {
  uint8_t bearer, direction;
  uint8_t sn_bits;
  bool srb, sdap_header;
  std::optional<Key> k_enc, k_int;  // AES; nullopt: not applied

  Bytes pdu(uint32_t count, const Bytes& sdu) const {
    Bytes pdu;
    const uint8_t first = srb ? 0 : 0x80;
    if (sn_bits == 18) {
      pdu.push_back(static_cast<uint8_t>(first | (count >> 16 & 0x03)));
    } else {
      pdu.push_back(static_cast<uint8_t>(first | (count >> 8 & 0x0F)));
    }
    if (sn_bits == 18) {
      pdu.push_back(static_cast<uint8_t>(count >> 8));
    }
    pdu.push_back(static_cast<uint8_t>(count));
    const size_t clear = pdu.size() + (sdap_header ? 1 : 0);
    pdu.insert(pdu.end(), sdu.begin(), sdu.end());

    // COUNT || BEARER || DIRECTION || 0^26
    const Bytes prefix = {static_cast<uint8_t>(count >> 24),
                          static_cast<uint8_t>(count >> 16),
                          static_cast<uint8_t>(count >> 8),
                          static_cast<uint8_t>(count),
                          static_cast<uint8_t>(bearer << 3 | direction << 2),
                          0,
                          0,
                          0};
    if (k_int) {
      Bytes message = prefix;
      message.insert(message.end(), pdu.begin(), pdu.end());
      Bytes tag(16);
      size_t size = 0;
      EXPECT_NE(EVP_Q_mac(nullptr, "CMAC", nullptr, "AES-128-CBC", nullptr, k_int->data(), 16,
                          message.data(), message.size(), tag.data(), tag.size(), &size),
                nullptr);
      EXPECT_EQ(size, 16U);
      pdu.insert(pdu.end(), tag.begin(), tag.begin() + 4);
    } else if (srb) {
      pdu.insert(pdu.end(), 4, 0);
    }
    if (k_enc) {
      Bytes counter = prefix;
      counter.resize(16);
      const std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)> context(
          EVP_CIPHER_CTX_new(), EVP_CIPHER_CTX_free);
      EXPECT_EQ(EVP_EncryptInit_ex(context.get(), EVP_aes_128_ctr(), nullptr, k_enc->data(),
                                   counter.data()),
                1);
      int size = 0;
      const Bytes plain(pdu.begin() + static_cast<ptrdiff_t>(clear), pdu.end());
      EXPECT_EQ(EVP_EncryptUpdate(context.get(), pdu.data() + clear, &size, plain.data(),
                                  static_cast<int>(plain.size())),
                1);
      EXPECT_EQ(static_cast<size_t>(size), plain.size());
    }
    return pdu;
  }
};

Reference reference(const End::Setup& setup, bool downlink) {
  const SecurityConfig& security = setup.security;
  return {.bearer = static_cast<uint8_t>(setup.drb - 1),
          .direction = static_cast<uint8_t>(downlink ? 1 : 0),
          .sn_bits = setup.config.sn_bits,
          .srb = false,
          .sdap_header = downlink ? setup.config.sdap_dl_header : setup.config.sdap_ul_header,
          .k_enc = security.cipher && security.nea == NeaId::Nea2 ? std::optional(security.k_enc)
                                                                  : std::nullopt,
          .k_int = security.integrity ? std::optional(security.k_int) : std::nullopt};
}

Bytes random_sdu(std::mt19937_64& random, size_t size) {
  Bytes sdu(size);
  for (uint8_t& octet : sdu) {
    octet = static_cast<uint8_t>(random());
  }
  return sdu;
}

// What the gNB sends is what the reference builds, and what the reference builds for the uplink is
// received, for every DRB identity.
TEST(PdcpOpenssl, EveryBearerInBothDirections) {
  std::mt19937_64 random(20261223);
  for (DrbId drb = 1; drb <= 29; ++drb) {
    for (const uint8_t bits : {uint8_t{12}, uint8_t{18}}) {
      for (int variant = 0; variant < 8; ++variant) {
        End::Setup setup;
        setup.drb = drb;
        setup.config.sn_bits = bits;
        setup.config.sdap_dl_header = (variant & 1) != 0;
        setup.config.sdap_ul_header = (variant & 2) == 0;
        setup.security = security(NeaId::Nea2, NiaId::Nia2, (variant & 4) != 0,
                                  static_cast<uint8_t>(1 + variant));
        setup.first_count = static_cast<uint32_t>(random() % 0xFF000000);
        setup.small_blocks = 64;
        End gnb(setup);
        const Reference dl = reference(setup, true), ul = reference(setup, false);
        std::vector<Bytes> sdus;
        for (uint32_t i = 0; i < 7; ++i) {
          sdus.push_back(random_sdu(random, 2 + random() % 200));
          gnb.send(sdus.back());
        }
        const std::vector<Pdu> pdus = gnb.take_all();
        ASSERT_EQ(pdus.size(), sdus.size());
        for (uint32_t i = 0; i < 7; ++i) {
          const uint32_t count = setup.first_count + i;
          EXPECT_EQ(pdus[i].bytes, dl.pdu(count, sdus[i])) << "DRB " << int{drb};
          EXPECT_EQ(pdus[i].sn, count % (1U << bits));
          gnb.receive(ul.pdu(count, sdus[i]));
        }
        EXPECT_TRUE(gnb.sink.failures.empty());
        ASSERT_EQ(gnb.sink.sdus.size(), sdus.size());
        for (uint32_t i = 0; i < 7; ++i) {
          EXPECT_EQ(gnb.sink.sdus[i],
                    (Delivered{.epoch = kEpoch, .count = setup.first_count + i, .sdu = sdus[i]}));
        }
      }
    }
  }
}

// Every length around the blocks of AES, and the largest one; HFN changes on the way.
TEST(PdcpOpenssl, EveryLength) {
  std::mt19937_64 random(1);
  for (const uint8_t bits : {uint8_t{12}, uint8_t{18}}) {
    End::Setup setup;
    setup.config = um_config();
    setup.config.sn_bits = bits;
    setup.first_count = (5U << bits) - 100;
    End gnb(setup);
    setup.side = PdcpSide::Ue;
    End ue(setup);
    const Reference dl = reference(setup, true), ul = reference(setup, false);
    uint32_t count = setup.first_count;
    std::vector<size_t> sizes = {1400, 1500, 2160, 8999, 9000};
    for (size_t size = 1; size <= 200; ++size) {
      sizes.push_back(size);
    }
    for (const size_t size : sizes) {
      const Bytes sdu = random_sdu(random, size);
      for (End* end : {&gnb, &ue}) {
        end->send(sdu);
        const std::vector<Pdu> pdus = end->take_all();
        ASSERT_EQ(pdus.size(), 1U);
        ASSERT_EQ(pdus[0].bytes, (end == &gnb ? dl : ul).pdu(count, sdu)) << size;
        end->receive((end == &gnb ? ul : dl).pdu(count, sdu));
        ASSERT_EQ(end->sink.sdus.back().sdu, sdu);
        ASSERT_EQ(end->sink.sdus.back().count, count);
      }
      ++count;
    }
  }
}

// ran-protocols.md 4.5: after a re-establishment the same COUNT with the new keys, MAC-I included.
TEST(PdcpOpenssl, ReestablishedPdusAreThoseOfTheNewKeys) {
  std::mt19937_64 random(2);
  End::Setup setup;
  setup.first_count = 0x12345678;
  setup.config.sdap_dl_header = true;
  End gnb(setup);
  std::vector<Bytes> sdus;
  for (uint32_t i = 0; i < 30; ++i) {
    sdus.push_back(random_sdu(random, 2 + random() % 1500));
    gnb.send(sdus.back());
  }
  EXPECT_EQ(gnb.take_all().size(), 30U);
  gnb.delivered(0x12345678 % (1U << 18) + 4);
  for (uint16_t epoch = 2; epoch < 9; ++epoch) {
    setup.security = security(epoch % 3 == 0 ? NeaId::Nea0 : NeaId::Nea2, NiaId::Nia2, true,
                              static_cast<uint8_t>(epoch));
    gnb.reestablish(epoch, setup.security);
    gnb.tx_barrier(epoch);
    gnb.rx_barrier(epoch);
    gnb.pump(epoch == 8 ? UINT32_MAX : 8000);
    const std::vector<Pdu> pdus = gnb.take();
    if (epoch == 8) {
      EXPECT_EQ(pdus.size(), 25U);
    }
    const Reference dl = reference(setup, true);
    for (uint32_t i = 0; i < pdus.size(); ++i) {
      EXPECT_EQ(pdus[i].bytes, dl.pdu(setup.first_count + 5 + i, sdus[5 + i]));
    }
  }
}

TEST(PdcpOpenssl, Srbs) {
  class Messages final : public ISrbSink {
   public:
    void on_srb_sdu(UeKey, Lcid, const BufferView& message) override {
      messages.emplace_back(message.bytes().begin(), message.bytes().end());
    }
    void on_srb_integrity_failure(UeKey, Lcid) override { ADD_FAILURE(); }
    void on_srb_stuck(UeKey, Lcid) override { ADD_FAILURE(); }
    std::vector<Bytes> messages;
  };
  std::mt19937_64 random(3);
  Pool small{2304, 8}, large{9344, 2};
  for (const PdcpSide side : {PdcpSide::Gnb, PdcpSide::Ue}) {
    for (const Lcid lcid : {Lcid{1}, Lcid{2}}) {
      auto ring = std::make_unique<DlSrbRing>();
      const auto factory = make_srb_pdcp_factory(side, *ring, *small, *large);
      Messages sink;
      const BearerId bearer{.ue = kUe, .lcid = lcid, .epoch = 1};
      const auto srb = factory->create(bearer, sink);
      SecurityConfig config{};  // no security, SMC, then everything
      Reference sent{.bearer = static_cast<uint8_t>(lcid - 1),
                     .direction = static_cast<uint8_t>(side == PdcpSide::Gnb ? 1 : 0),
                     .sn_bits = 12,
                     .srb = true,
                     .sdap_header = false,
                     .k_enc = std::nullopt,
                     .k_int = std::nullopt};
      for (uint32_t count = 0; count < 5000; ++count) {
        if (count == 3 || count == 5) {
          config = security(NeaId::Nea2, NiaId::Nia2, true, 7);
          config.cipher = count == 5;
          srb->set_tx_security(config);
          srb->set_rx_security(config);
          sent.k_int = config.k_int;
          sent.k_enc = config.cipher ? std::optional(config.k_enc) : std::nullopt;
        }
        Reference received = sent;
        received.direction ^= 1;
        const Bytes message = random_sdu(random, 1 + random() % 40);
        srb->send(small.buffer(message, 2));
        RlcSdu sdu{};
        ASSERT_TRUE(ring->try_pop(sdu));
        const BufferPtr pdu = BufferPtr::adopt(sdu.sdu);
        ASSERT_EQ(Bytes(pdu.bytes().begin(), pdu.bytes().end()), sent.pdu(count, message));
        srb->on_sdu({.bearer = bearer,
                     .sdu = small.buffer(received.pdu(count, message)).release(),
                     .barrier = false});
        ASSERT_EQ(sink.messages.size(), count + 1);
        ASSERT_EQ(sink.messages.back(), message);
      }
    }
  }
}

}  // namespace
}  // namespace gstack::ran::test
