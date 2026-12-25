// The octets on N2 and on the air of one call against those of pycrate (gen_vectors.py).

#include <gtest/gtest.h>

#include <charconv>
#include <fstream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>

#include "tests/ran/rrc_voice/gnb.h"

namespace gstack::ran::rrc::test {
namespace {

using namespace ngap::test;

const Bytes& vector_of(const std::string& name) {
  static const std::map<std::string, Bytes> kVectors = [] {
    std::ifstream in(GSTACK_RRC_VOICE_VECTORS);
    std::map<std::string, Bytes> vectors;
    for (std::string line; std::getline(in, line);) {
      std::istringstream words(line);
      std::string key, hex;
      words >> key >> hex;
      Bytes octets;
      for (size_t i = 0; i + 1 < hex.size(); i += 2) {
        uint8_t octet = 0;
        std::from_chars(hex.data() + i, hex.data() + i + 2, octet, 16);
        octets.push_back(octet);
      }
      vectors[key] = octets;
    }
    return vectors;
  }();
  const auto it = kVectors.find(name);
  if (it == kVectors.end()) throw std::runtime_error("no vector " + name);
  return it->second;
}

Octets ie_of(const std::string& name, unsigned id) {
  return parse(vector_of(name)).value_or(Pdu{}).value(id);
}

TEST(Vectors, ValuesOfTheAmf) {
  N2Flow voice = kVoiceFlow;
  voice.notification_control = true;
  voice.arp = 2;
  voice.can_preempt = true;
  EXPECT_EQ(ie_of("call_request", ie::kSessionsModify),
            sessions_to_modify({{2, modify_transfer({voice}, {}), Octets{0x7E, 0x51}}}));
  voice.gfbr_dl = voice.gfbr_ul = 10'000'000;
  EXPECT_EQ(ie_of("call_request_too_much", ie::kSessionsModify),
            sessions_to_modify({{2, modify_transfer({voice}, {}), Octets{0x7E, 0x51}}}));
  EXPECT_EQ(ie_of("call_end_request", ie::kSessionsModify),
            sessions_to_modify({{2, modify_transfer({}, {2}), Octets{0x7E, 0x52}}}));
  EXPECT_EQ(ie_of("notify_not_fulfilled", ie::kSessionsNotify),
            session_list({{2, notify_transfer({{2, false}})}}));
  EXPECT_EQ(ie_of("notify_fulfilled", ie::kSessionsNotify),
            session_list({{2, notify_transfer({{2, true}})}}));
  EXPECT_EQ(ie_of("notify_preempted", ie::kSessionsNotify),
            session_list({{2, notify_transfer({}, {2})}}));
  const KeyOctets key = key_of(0x40);
  EXPECT_EQ(ie_of("new_key_request", ie::kSecurityKey), Octets(key.begin(), key.end()));
}

// 2.4.1, 2.11, 6.8.3, 6.8.4, 6.8.6, 7.2
TEST(Vectors, ACallOctetForOctet) {
  Network::Options options = Network::defaults();
  options.options.drx = true;
  Gnb gnb(options);
  TestUe& ue = gnb.attach();
  ASSERT_EQ(gnb.ran_id_of(ue), 0U);
  ASSERT_EQ(gnb.amf_id_of(ue), 1U);
  const auto exchange = [&](const std::string& request, const std::string& response) {
    gnb.amf_sends(ue, vector_of(request));
    EXPECT_EQ(gnb.next_raw(ue).octets, vector_of(response)) << response;
  };
  exchange("capability_check_request", "capability_check_response");
  exchange("call_request", "call_response");
  EXPECT_EQ(ue.last("rrcReconfiguration"), vector_of("air_call"));

  const auto slot_reports = [&](L2Event::Type type, const std::string& notify) {
    gnb.send_event(ue, type, [](L2Event& event) { event.lcid = drb_lcid(3); });
    EXPECT_EQ(gnb.next_raw(ue).octets, vector_of(notify)) << notify;
  };
  slot_reports(L2Event::Type::GbrNotFulfilled, "notify_not_fulfilled");
  slot_reports(L2Event::Type::GbrFulfilled, "notify_fulfilled");

  // Only the call has packets. Then there is something else, for a while.
  const auto pass_with = [&](Qfi qfi, int seconds) {
    for (int i = 0; i < 10 * seconds; ++i) {
      gnb.send_dl(ue, qfi == Gnb::kDataQfi ? Gnb::kInternet : Gnb::kIms, qfi, gnb.next_sdu());
      gnb.pass(100);
    }
  };
  pass_with(Gnb::kVoiceQfi, 8);
  EXPECT_EQ(ue.last("rrcReconfiguration"), vector_of("air_drx_on"));
  pass_with(Gnb::kDataQfi, 2);
  EXPECT_EQ(ue.last("rrcReconfiguration"), vector_of("air_drx_off"));
  pass_with(Gnb::kVoiceQfi, 8);
  EXPECT_EQ(ue.last("rrcReconfiguration"), vector_of("air_drx_on_again"));
  EXPECT_TRUE(gnb.is_silent(ue)) << "nothing of this is for the AMF";

  exchange("call_end_request", "call_end_response");
  EXPECT_EQ(ue.last("rrcReconfiguration"), vector_of("air_call_end"));
  exchange("call_request_too_much", "call_response_too_much");
  EXPECT_EQ(ue.last("rrcReconfiguration"), vector_of("air_call_end")) << "nothing for the UE";

  ue.next_k_gnb = key_of(0x40);
  exchange("new_key_request", "new_key_response");
  EXPECT_EQ(Bytes(ue.k_gnb.begin(), ue.k_gnb.end()), vector_of("next_key"));
  gnb.talk(ue);
}

TEST(Vectors, APreemptedCallOctetForOctet) {
  Gnb gnb;
  TestUe& ue = gnb.attach();
  N2Flow voice = kVoiceFlow;
  voice.arp = 12;
  voice.preemptable = true;
  ASSERT_TRUE(gnb.start_call(ue, voice));
  TestUe& other = gnb.attach();
  gnb.send_event(ue, L2Event::Type::LinkRate, [](L2Event& event) {
    event.link_rate = {.dl_kbps = 100, .ul_kbps = 100};  // it has 0.44 of the cell now
  });
  voice.arp = 2;
  voice.preemptable = false;
  voice.can_preempt = true;
  gnb.send_event(other, L2Event::Type::LinkRate,
                 [](L2Event& event) { event.link_rate = {.dl_kbps = 100, .ul_kbps = 100}; });
  ASSERT_TRUE(gnb.start_call(other, voice));
  gnb.pass(20);
  EXPECT_EQ(gnb.next_raw(ue).octets, vector_of("notify_preempted"));
  EXPECT_FALSE(Gnb::drb_of(ue, Gnb::kIms, Gnb::kVoiceQfi));
  gnb.talk(ue);
  gnb.talk(other);
}

}  // namespace
}  // namespace gstack::ran::rrc::test
