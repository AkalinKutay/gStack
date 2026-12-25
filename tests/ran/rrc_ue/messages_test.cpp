#include <gtest/gtest.h>

#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>

#include "tests/ran/rrc_ue/network.h"

// Every kind of message that RRC sends, octet by octet as pycrate encodes the values of
// ran-protocols.md (gen_vectors.py).
namespace gstack::ran::rrc::test {
namespace {

Bytes expected(const std::string& name) {
  std::ifstream in(GSTACK_RRC_UE_VECTORS);
  std::string line;
  while (std::getline(in, line)) {
    std::istringstream fields(line);
    std::string found, type, hex;
    fields >> found >> type >> hex;
    if (found != name) continue;
    Bytes octets;
    for (size_t i = 0; i + 1 < hex.size(); i += 2) {
      octets.push_back(static_cast<uint8_t>(std::stoi(hex.substr(i, 2), nullptr, 16)));
    }
    return octets;
  }
  throw std::runtime_error("no vector " + name);
}

TEST(Messages, AreThoseOfTheProtocol) {
  Network net;
  net.start();
  TestUe& ue = net.add_ue();
  net.secure(ue);
  EXPECT_EQ(ue.last("rrcSetup"), expected("setup"));
  EXPECT_EQ(ue.last("securityModeCommand"), expected("security_mode_command"));
  EXPECT_EQ(ue.last("ueCapabilityEnquiry"), expected("capability_enquiry"));

  net.set_up_session(ue, 1, {Network::flow(9, 9)});
  EXPECT_EQ(ue.last("rrcReconfiguration"), expected("session"));
  SessionModify call{};
  call.id = 1;
  call.add_or_modify = {Network::voice(1)};
  call.nas = {0x51};
  net.deliver(ue, SessionModifyRequest{{call}});
  net.run();
  EXPECT_EQ(ue.last("rrcReconfiguration"), expected("call"));
  call.add_or_modify.clear();
  call.release = {{1, {}}};
  call.nas = {0x52};
  net.deliver(ue, SessionModifyRequest{{call}});
  net.run();
  EXPECT_EQ(ue.last("rrcReconfiguration"), expected("call_end"));

  net.slot.send_c_rnti(ue.c_rnti);
  net.run();
  EXPECT_EQ(ue.last("rrcReconfiguration"), expected("ul_resources"));
  ue.next_k_gnb = KeyOctets{1, 2, 3};
  net.deliver(ue, ContextModificationRequest{*ue.next_k_gnb, {}, {}, {}});
  net.run();
  EXPECT_EQ(ue.last("rrcReconfiguration"), expected("key_refresh"));

  ue.reestablish();
  net.run();
  EXPECT_EQ(ue.last("rrcReestablishment"), expected("reestablishment"));
  EXPECT_EQ(ue.last("rrcReconfiguration"), expected("after_reestablishment"));
  net.send_up_event(ue, UpEvent::Type::CountThreshold, 1, 1, 0xFFF00000);
  EXPECT_EQ(ue.last("rrcReconfiguration"), expected("replacement"));
  net.deliver(ue, DownlinkNas{{0x7E, 0x61}, {}});
  net.run();
  EXPECT_EQ(ue.last("dlInformationTransfer"), expected("information_transfer"));
  EXPECT_TRUE(net.consistent(ue));
  net.deliver(ue, ContextReleaseCommand{});
  net.run();
  EXPECT_EQ(ue.last("rrcRelease"), expected("release"));

  net.rrc->set_admission(false);
  ue.connect();
  net.run();
  EXPECT_EQ(ue.last("rrcReject"), expected("reject"));
}

// The same UE in a cell of 40 MHz. The octets of both widths are in rrc_codec; here the UE reads
// every message, and DciAudit compares the DCI sizes that follow from them.
TEST(Messages, FitACellOf40Mhz) {
  Network::Options options = Network::defaults();
  options.bandwidth_mhz = 40;
  Network net(options);
  TestUe& ue = net.active_ue();
  net.set_up_session(ue, 2, {Network::flow(5, 5), Network::voice(1)});
  net.slot.send_c_rnti(ue.c_rnti);
  net.run();
  ue.next_k_gnb = KeyOctets{4};
  net.deliver(ue, ContextModificationRequest{*ue.next_k_gnb, {}, {}, {}});
  net.run();
  ue.reestablish();
  net.run();
  EXPECT_TRUE(net.consistent(ue));
  EXPECT_EQ(ue.drbs.size(), 3U);
}

}  // namespace
}  // namespace gstack::ran::rrc::test
