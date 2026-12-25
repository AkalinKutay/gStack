#include "tests/ims/client/sdp.h"

#include <gtest/gtest.h>

#include <string>
#include <string_view>
#include <vector>

namespace gstack::ims_client {
namespace {

const std::vector<const CodecProfile*> kOurs{find_codec("EVS", 24400), find_codec("AMR-WB", 23850),
                                             find_codec("AMR", 12200)};

// TS 26.114 V17.9.0, Tables 6.7, 6.8 and 6.9, IPv4; packet = 40 bytes of headers + payload, 20 ms.
TEST(Codecs, BandwidthMatchesTheTablesAndThePacketSize) {
  EXPECT_EQ(find_codec("AMR", 12200)->bandwidth_kbps, 29U);
  EXPECT_EQ(find_codec("AMR-WB", 12650)->bandwidth_kbps, 30U);
  EXPECT_EQ(find_codec("AMR-WB", 23850)->bandwidth_kbps, 41U);
  EXPECT_EQ(find_codec("evs", 13200)->bandwidth_kbps, 30U);
  EXPECT_EQ(find_codec("EVS", 24400)->bandwidth_kbps, 42U);
  EXPECT_EQ(find_codec("EVS", 1), nullptr);
  for (const CodecProfile& codec : known_codecs()) {
    const uint32_t bits_per_second = (codec.payload_bytes + 40) * 8 * 50;
    EXPECT_EQ(codec.bandwidth_kbps, (bits_per_second + 999) / 1000) << codec.name;
  }
}

// The example of ims.md 3.3 with session part.
TEST(Sdp, ReadsTheMeasuredOffer) {
  const auto sdp = parse_sdp(
      "v=0\r\no=- 1 2 IN IP4 10.46.0.10\r\ns=-\r\nc=IN IP4 10.46.0.10\r\nt=0 0\r\n"
      "m=audio 49152 RTP/AVP 96\r\nb=AS:42\r\nb=RS:600\r\nb=RR:2000\r\n"
      "a=rtpmap:96 EVS/16000/1\r\na=sendonly\r\n");
  ASSERT_TRUE(sdp) << sdp.error().message;
  EXPECT_EQ(sdp.value().address, "10.46.0.10");
  EXPECT_EQ(sdp.value().session_id, 1U);
  EXPECT_EQ(sdp.value().version, 2U);
  const AudioMedia& audio = sdp.value().audio;
  EXPECT_EQ(audio.port, 49152);
  EXPECT_EQ(audio.rtcp_port, 49153);
  EXPECT_EQ(audio.bandwidth_kbps, 42U);
  EXPECT_EQ(audio.rtcp_sender_bps, 600U);
  EXPECT_EQ(audio.rtcp_receiver_bps, 2000U);
  EXPECT_EQ(audio.direction, Direction::sendonly);
  EXPECT_FALSE(audio.preconditions);
}

// RFC 3312, 7: the example of an answer that asks for a confirmation.
TEST(Sdp, ReadsPreconditions) {
  const auto sdp = parse_sdp(
      "v=0\r\nc=IN IP4 192.0.2.4\r\nm=audio 20002 RTP/AVP 0\r\na=curr:qos local none\r\n"
      "a=curr:qos remote sendrecv\r\na=des:qos mandatory local sendrecv\r\n"
      "a=des:qos mandatory remote sendrecv\r\na=conf:qos remote sendrecv\r\n");
  ASSERT_TRUE(sdp);
  ASSERT_TRUE(sdp.value().audio.preconditions);
  const Preconditions& qos = *sdp.value().audio.preconditions;
  EXPECT_FALSE(qos.local_ready);
  EXPECT_TRUE(qos.remote_ready);
  EXPECT_EQ(qos.remote_strength, "mandatory");
  EXPECT_TRUE(qos.confirm_remote);
}

TEST(Sdp, MediaLevelOverridesTheSession) {
  const auto sdp = parse_sdp(
      "v=0\nc=IN IP4 10.0.0.1\na=inactive\nm=video 5000 RTP/AVP 113 114\na=sendonly\n"
      "m=audio 49152 RTP/AVP 96\nc=IN IP4 10.0.0.2\na=rtcp:50001\nm=audio 6000 RTP/AVP 0\n");
  ASSERT_TRUE(sdp) << sdp.error().message;
  EXPECT_EQ(sdp.value().address, "10.0.0.2");
  EXPECT_EQ(sdp.value().audio.direction, Direction::inactive);
  EXPECT_EQ(sdp.value().audio.rtcp_port, 50001);
  ASSERT_EQ(sdp.value().before_audio.size(), 1U);
  EXPECT_EQ(sdp.value().before_audio[0].formats, "113 114");
  ASSERT_EQ(sdp.value().after_audio.size(), 1U);
  EXPECT_EQ(sdp.value().after_audio[0].port, 6000);
}

// Found by ims_client_parser_fuzz: the second 105 was written with an empty a=rtpmap line, which
// took the name from the first one when the text was read again.
TEST(Sdp, ARepeatedPayloadTypeCountsOnce) {
  const auto sdp = parse_sdp(
      "v=0\r\nc=IN IP4 10.46.0.11\r\nm=audio 50000 RTP/AVP 105 0 105\r\n"
      "a=rtpmap:105 telephone-event/16000\r\na=fmtp:105 0-15\r\n");
  ASSERT_TRUE(sdp) << sdp.error().message;
  const std::vector<PayloadType>& types = sdp.value().audio.payload_types;
  ASSERT_EQ(types.size(), 2U);
  EXPECT_EQ(types[0].number, 105);
  EXPECT_EQ(types[0].encoding, "telephone-event/16000");
  EXPECT_EQ(types[0].fmtp, "0-15");
  EXPECT_EQ(types[1].number, 0);
  const std::string written = to_string(sdp.value());
  const auto again = parse_sdp(written);
  ASSERT_TRUE(again) << again.error().message;
  EXPECT_EQ(to_string(again.value()), written);
}

TEST(Sdp, WritesAnOfferWithPreconditions) {
  SessionDescription sdp;
  sdp.session_id = 7;
  sdp.version = 1;
  sdp.address = "10.46.0.10";
  sdp.audio = {
      .port = 49152,
      .payload_types = {{96, "EVS/16000/1", "bw=nb-swb"}, {99, "telephone-event/16000", ""}},
      .bandwidth_kbps = 42,
      .rtcp_sender_bps = 600,
      .rtcp_receiver_bps = 2000,
      .rtcp_port = 49153,
      .direction = Direction::sendrecv,
      .preconditions = Preconditions{}};
  sdp.after_audio.push_back({"video", 49154, "RTP/AVP", "113", "a=rtpmap:113 H264/90000\r\n"});
  EXPECT_EQ(to_string(sdp),
            "v=0\r\no=- 7 1 IN IP4 10.46.0.10\r\ns=-\r\nc=IN IP4 10.46.0.10\r\nt=0 0\r\n"
            "m=audio 49152 RTP/AVP 96 99\r\nb=AS:42\r\nb=RS:600\r\nb=RR:2000\r\n"
            "a=rtpmap:96 EVS/16000/1\r\na=fmtp:96 bw=nb-swb\r\n"
            "a=rtpmap:99 telephone-event/16000\r\na=ptime:20\r\na=maxptime:240\r\n"
            "a=curr:qos local none\r\na=curr:qos remote none\r\n"
            "a=des:qos mandatory local sendrecv\r\na=des:qos optional remote sendrecv\r\n"
            "a=sendrecv\r\n"
            "m=video 49154 RTP/AVP 113\r\na=rtpmap:113 H264/90000\r\n");
  const auto again = parse_sdp(to_string(sdp));
  ASSERT_TRUE(again);
  sdp.after_audio[0].attributes.clear();  // not read
  EXPECT_EQ(to_string(again.value()), to_string(sdp));
}

TEST(Sdp, RefusesBrokenDescriptions) {
  for (const std::string_view bad :
       {"", "v=0\r\n", "v=0\r\nc=IN IP4 1.2.3.4\r\nm=audio x RTP/AVP 0\r\n",
        "v=0\r\nc=IN IP4 1.2.3.4\r\nm=audio 5000 RTP/AVP 128\r\n",
        "v=0\r\nc=IN IP4 1.2.3.4\r\nm=audio 5000\r\n", "v=0\r\nm=audio 5000 RTP/AVP 0\r\n",
        "v=0\r\nc=IN IP6 ::1\r\nm=audio 5000 RTP/AVP 0\r\n", "v0\r\n",
        "v=0\r\no=- 1 1\r\nc=IN IP4 1.2.3.4\r\nm=audio 5000 RTP/AVP 0\r\n",
        "v=0\r\nc=IN IP4 1.2.3.4\r\nm=video 5000 RTP/AVP 113\r\n"}) {
    EXPECT_FALSE(parse_sdp(bad)) << bad;
  }
}

// TS 26.114, Table A.14.1 (shortened): the numbers are the other side's.
TEST(ChooseCodec, TakesOurPreferenceWithTheirNumber) {
  AudioMedia offer;
  offer.payload_types = {{100, "AMR/8000/1", ""},
                         {98, "AMR-WB/16000/1", "octet-align=1"},
                         {99, "AMR-WB/16000", "max-red=220"},
                         {97, "EVS/16000/2", ""}};
  const auto chosen = choose_codec(offer, kOurs);
  ASSERT_TRUE(chosen);
  EXPECT_EQ(chosen->profile->name, "AMR-WB");
  EXPECT_EQ(chosen->payload_type.number, 99);
  offer.payload_types = {{0, "PCMU/8000", ""}};
  EXPECT_FALSE(choose_codec(offer, kOurs));
}

TEST(Direction, IsSeenReversedByTheOtherSide) {
  EXPECT_EQ(reversed(Direction::sendonly), Direction::recvonly);
  EXPECT_EQ(reversed(Direction::sendrecv), Direction::sendrecv);
  EXPECT_EQ(common(Direction::sendonly, Direction::sendrecv), Direction::sendonly);
  EXPECT_EQ(common(Direction::sendonly, Direction::recvonly), Direction::inactive);
  EXPECT_TRUE(sends(Direction::sendonly));
  EXPECT_FALSE(sends(Direction::recvonly));
}

}  // namespace
}  // namespace gstack::ims_client
