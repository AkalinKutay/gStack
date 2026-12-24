#include "tests/ims/client/sec_agree.h"

#include <gtest/gtest.h>

#include <string>
#include <vector>

namespace gstack::ims_client {
namespace {

using Lines = std::vector<std::string>;
using Offers = std::vector<SecurityOffer>;

const SecurityParameters kUe{.spi_c = 11111, .spi_s = 22222, .port_c = 5071, .port_s = 5070};

// As Kamailio wrote it in the measurements for ims.md 6.7.
constexpr const char* kKamailio =
    "ipsec-3gpp;q=0.1;prot=esp;mod=trans;spi-c=1073741824;spi-s=1073741825;port-c=5100;"
    "port-s=6100;alg=hmac-sha-1-96;ealg=null";

TEST(SecurityClient, ListsTheOffersInOrder) {
  const Offers offers{{"hmac-md5-96", "des-ede3-cbc"}, {"hmac-sha-1-96", "null"}};
  EXPECT_EQ(security_client(offers, kUe, true),
            "ipsec-3gpp;alg=hmac-md5-96;ealg=des-ede3-cbc;prot=esp;mod=trans;spi-c=11111;"
            "spi-s=22222;port-c=5071;port-s=5070,"
            "ipsec-3gpp;alg=hmac-sha-1-96;ealg=null;prot=esp;mod=trans;spi-c=11111;spi-s=22222;"
            "port-c=5071;port-s=5070");
  EXPECT_EQ(security_client(Offers{{"hmac-sha-1-96", "null"}}, kUe, false),
            "ipsec-3gpp;alg=hmac-sha-1-96;ealg=null;spi-c=11111;spi-s=22222;port-c=5071;"
            "port-s=5070");
}

TEST(SecurityAgreement, ReadsTheServersParameters) {
  const auto agreement = agree_security(Lines{kKamailio}, Offers{{"hmac-sha-1-96", "null"}}, kUe);
  ASSERT_TRUE(agreement) << agreement.error().message;
  const SaSet& sa = agreement.value().sa;
  EXPECT_EQ(sa.integrity, Integrity::hmac_sha1_96);
  EXPECT_EQ(sa.encryption, Encryption::null);
  EXPECT_EQ(sa.pcscf.spi_c, 1073741824U);
  EXPECT_EQ(sa.pcscf.spi_s, 1073741825U);
  EXPECT_EQ(sa.pcscf.port_c, 5100);
  EXPECT_EQ(sa.pcscf.port_s, 6100);
  EXPECT_EQ(sa.ue.spi_c, 11111U);
  EXPECT_EQ(sa.ue.port_s, 5070);
  EXPECT_EQ(agreement.value().verify, kKamailio);
}

// RFC 3329, 2.3.1: the highest q that the client knows, whatever the order.
TEST(SecurityAgreement, FollowsTheServersPreference) {
  const std::string tail = ";spi-c=1000;spi-s=1001;port-c=5100;port-s=6100";
  const Lines server{"tls;q=1.0, ipsec-3gpp;q=0.9;alg=aes-gmac;ealg=null" + tail,
                     "ipsec-3gpp;q=0.2;alg=hmac-md5-96;ealg=aes-cbc" + tail +
                         ",ipsec-3gpp;q=0.25;alg=hmac-sha-1-96" + tail};
  const Offers all{{"aes-gmac", "null"}, {"hmac-md5-96", "aes-cbc"}, {"hmac-sha-1-96", "null"}};
  const auto agreement = agree_security(server, all, kUe);
  ASSERT_TRUE(agreement) << agreement.error().message;
  EXPECT_EQ(agreement.value().sa.integrity, Integrity::hmac_sha1_96);
  EXPECT_EQ(agreement.value().sa.encryption, Encryption::null);  // the default without ealg
  EXPECT_EQ(agreement.value().verify, server[0] + ", " + server[1]);

  const auto second = agree_security(server, Offers{{"hmac-md5-96", "aes-cbc"}}, kUe);
  ASSERT_TRUE(second);
  EXPECT_EQ(second.value().sa.integrity, Integrity::hmac_md5_96);
  EXPECT_EQ(second.value().sa.encryption, Encryption::aes_cbc);
}

TEST(SecurityAgreement, RefusesWhatTheStandardForbids) {
  const Offers offers{{"hmac-sha-1-96", "null"}};
  const auto refuses = [&](const std::string& parameters) {
    return !agree_security(Lines{"ipsec-3gpp;alg=hmac-sha-1-96;ealg=null;" + parameters}, offers,
                           kUe);
  };
  EXPECT_FALSE(refuses("spi-c=1000;spi-s=1001;port-c=5100;port-s=6100"));
  EXPECT_TRUE(refuses("spi-c=11111;spi-s=1001;port-c=5100;port-s=6100"));  // the UE's SPI
  EXPECT_TRUE(refuses("spi-c=1000;spi-s=1000;port-c=5100;port-s=6100"));
  EXPECT_TRUE(refuses("spi-c=255;spi-s=1001;port-c=5100;port-s=6100"));  // reserved
  EXPECT_TRUE(refuses("spi-c=1000;spi-s=1001;port-c=5100;port-s=5060"));
  EXPECT_TRUE(refuses("spi-c=1000;spi-s=1001;port-c=6100;port-s=6100"));  // one port for both
  EXPECT_TRUE(refuses("spi-c=1000;spi-s=1001;port-c=5100"));
  EXPECT_TRUE(refuses("spi-c=1000;spi-s=1001;port-c=5100;port-s=6100;mod=tun"));
  EXPECT_TRUE(refuses("spi-c=1000;spi-s=4294967296;port-c=5100;port-s=6100"));
  EXPECT_TRUE(refuses("spi-c=1000;spi-s=1001;port-c=5100;port-s=6100;q=1.5"));
  EXPECT_FALSE(agree_security(Lines{}, offers, kUe));
  EXPECT_FALSE(agree_security(Lines{kKamailio}, Offers{{"hmac-md5-96", "null"}}, kUe));
}

}  // namespace
}  // namespace gstack::ims_client
