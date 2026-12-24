#include "tests/ims/client/digest.h"

#include <gtest/gtest.h>

#include <array>
#include <string>
#include <string_view>
#include <vector>

#include "tests/ims/client/text.h"

namespace gstack::ims_client {
namespace {

// RFC 2617, 3.5.
TEST(Digest, MatchesTheExampleOfRfc2617) {
  const Credentials credentials{.username = "Mufasa",
                                .realm = "testrealm@host.com",
                                .uri = "/dir/index.html",
                                .nonce = "dcd98b7102dd2f0e8b11d0f600bfb0c093",
                                .algorithm = "MD5",
                                .opaque = {},
                                .password = "Circle Of Life",
                                .cnonce = "0a4f113b",
                                .nonce_count = 1,
                                .qop_auth = true};
  EXPECT_EQ(digest_response(credentials, "GET"), "6629fae49393a05397450978507c4ef1");
}

// The three header lines are what a standard S-CSCF, Kamailio and an unknown one would send.
TEST(Challenge, TakesTheTopmostSupportedAlgorithm) {
  const std::vector<std::string> headers{
      R"(Digest realm="other", nonce="AAAA", algorithm=AKAv2-SHA-256, qop="auth")",
      R"(Digest realm="ims.test", nonce="ABEiM0RVZneImaq7zN3u/zy8MaQwBwAAOoUOheAU4SA=", )"
      R"(algorithm=AKAv1-MD5, qop="auth,auth-int", opaque="x")",
      R"(Digest realm="second", nonce="ABEiM0RVZneImaq7zN3u/zy8MaQwBwAAOoUOheAU4SA=", )"
      R"(algorithm=AKAv1-MD5)"};
  const Result<Challenge> challenge = select_challenge(headers);
  ASSERT_TRUE(challenge) << challenge.error().message;
  EXPECT_EQ(challenge.value().realm, "ims.test");
  EXPECT_EQ(challenge.value().opaque, "x");
  EXPECT_TRUE(challenge.value().qop_auth);
  EXPECT_EQ(to_hex(challenge.value().rand), "00112233445566778899aabbccddeeff");
  EXPECT_EQ(to_hex(challenge.value().autn), "3cbc31a4300700003a850e85e014e120");
}

TEST(Challenge, RefusesWhatItCannotAnswer) {
  const auto refuses = [](const std::string& header) {
    return !select_challenge(std::array{header});
  };
  EXPECT_TRUE(refuses(R"(Digest realm="r", nonce="AAAA", algorithm=AKAv2-SHA-256)"));
  EXPECT_TRUE(refuses(R"(Digest realm="r", nonce="AAAA")"));  // MD5 with a password
  EXPECT_TRUE(refuses(R"(Digest realm="r", nonce="AAAA", algorithm=AKAv1-MD5)"));  // too short
  EXPECT_TRUE(refuses(R"(Digest nonce="AAAA", algorithm=AKAv1-MD5)"));
  EXPECT_TRUE(refuses("Basic realm=\"r\""));
}

class Authorization : public testing::Test {
 protected:
  const Credentials credentials_{.username = "u@d",
                                 .realm = "d",
                                 .uri = "sip:d",
                                 .nonce = "N",
                                 .algorithm = "AKAv1-MD5",
                                 .opaque = {},
                                 .password = std::string("\x01\x00\xff\x02\x03\x04\x05\x06", 8),
                                 .cnonce = "c",
                                 .nonce_count = 2,
                                 .qop_auth = true};
  const Auts auts_{'f', 'o', 'o', 'b', 'a', 'r', 'f', 'o', 'o', 'b', 'a', 'r', 'f', 'o'};
};

// TS 24.229, 5.1.1.2.2 a).
TEST_F(Authorization, IsEmptyAtFirst) {
  EXPECT_EQ(first_authorization("u@d", "d"),
            R"(Digest username="u@d",realm="d",uri="sip:d",nonce="",response="")");
}

// The response was computed with Python's hashlib over the binary password (RFC 3310, 3.3).
TEST_F(Authorization, AnswersWithTheBinaryResponse) {
  EXPECT_EQ(answer_authorization(credentials_),
            R"(Digest username="u@d",realm="d",uri="sip:d",nonce="N",)"
            R"(response="c5f3c46035a491a7e55df5086ebf3063",algorithm=AKAv1-MD5,)"
            R"(cnonce="c",qop=auth,nc=00000002)");
}

// ims.md 2.3: a MAC failure has an empty response and no auts; a wrong SQN has one of three forms.
TEST_F(Authorization, ReportsInvalidChallenges) {
  const std::string head = R"(Digest username="u@d",realm="d",uri="sip:d",nonce="N")";
  EXPECT_EQ(mac_failure_authorization(credentials_), head + R"(,response="",algorithm=AKAv1-MD5)");
  const std::string tail = R"(,auts="Zm9vYmFyZm9vYmFyZm8=")";
  EXPECT_EQ(sync_failure_authorization(credentials_, auts_, AutsForm::empty_response),
            head + R"(,response="",algorithm=AKAv1-MD5)" + tail);
  EXPECT_EQ(sync_failure_authorization(credentials_, auts_, AutsForm::no_response),
            head + ",algorithm=AKAv1-MD5" + tail);
  // Computed with an empty password (RFC 3310, 3.4), also with hashlib.
  EXPECT_EQ(sync_failure_authorization(credentials_, auts_, AutsForm::computed_response),
            head + R"(,response="6e224be28b52a12f9ab9200dfa84a559",algorithm=AKAv1-MD5,)" +
                R"(cnonce="c",qop=auth,nc=00000002)" + tail);
}

}  // namespace
}  // namespace gstack::ims_client
