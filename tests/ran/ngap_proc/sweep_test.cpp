// Every message in every state (ran-protocols.md 13.1): what RRC gets and what the AMF gets.

#include <cstddef>
#include <iterator>
#include <string>
#include <tuple>

#include "tests/ran/ngap_proc/support.h"

namespace gstack::ran::ngap::test {
namespace {

// What a message leads to
//   r  RRC gets it
//   f  the failure message or the response of the procedure at once; RRC gets nothing
//   e  ERROR INDICATION with "incompatible state"
//   u  ERROR INDICATION with "unknown local UE NGAP ID"
//   a  the acknowledgement of the procedure; RRC gets something, too
//   -  neither RRC nor the AMF hears of it; in ContextSetup the failure message waits for the
//   answer
//      to the first request
constexpr char kNothing = '-';

class NgapSweep : public NgapTest {
 protected:
  static bool has_cause(const Pdu& pdu, Cause why) { return pdu.value(ie::kCause) == cause(why); }
  // Sends the message and tells what it has led to.
  char reaction(uint16_t stream, const Pdu& message) {
    amf.received.clear();
    const size_t before = rrc.from_ngap.size();
    amf.send(stream, message);
    run_quietly();
    const size_t to_rrc = rrc.from_ngap.size() - before;
    if (amf.received.empty()) return to_rrc == 1 ? 'r' : to_rrc == 0 ? kNothing : '?';
    const std::optional<Pdu> answer = parse(amf.received.front().octets);
    if (amf.received.size() != 1 || !answer) return '?';
    if (answer->procedure == procedure::kErrorIndication) {
      if (to_rrc != 0) return '?';
      return has_cause(*answer, kIncompatibleState) ? 'e'
             : has_cause(*answer, kUnknownLocalId)  ? 'u'
                                                    : '?';
    }
    if (answer->procedure != message.procedure || answer->type == kInitiating) return '?';
    if (to_rrc != 0) return 'a';
    return 'f';
  }
};

// --- Messages about a UE ----------------------------------------------------------------------

struct UeState {
  const char* name;
  // In the order of kUeMessages
  const char* reactions;
};
constexpr UeState kUeStates[] = {{"Unknown", "uuuuuuuu"},      {"Fresh", "rrrffefr"},
                                 {"ContextSetup", "r-rrrrrr"}, {"Active", "rfrrrrrr"},
                                 {"Releasing", "rfeffefe"},    {"Ended", "uuuuuuuu"}};
constexpr const char* kUeMessages[] = {
    "DownlinkNas",  "InitialContextSetup", "ContextRelease", "ContextModification",
    "SessionSetup", "SessionRelease",      "SessionModify",  "CapabilityCheck"};

class NgapUeSweep : public NgapSweep,
                    public testing::WithParamInterface<std::tuple<size_t, size_t>> {
 protected:
  UeKey enter(const std::string& state) {
    const UeKey ue{UeIndex{4}, 1};
    if (state == "Unknown") return ue;
    if (state == "Fresh") return attach(4);
    if (state == "ContextSetup") {
      attach(4);
      amf_sends(ue, context_setup_request(ue));
      rrc_gets<ContextSetupRequest>();
      return ue;
    }
    make_active(4, 1);
    if (state == "Releasing") {
      amf_sends(ue, release_command(ue));
      rrc_gets<ContextReleaseCommand>();
    } else if (state == "Ended") {
      amf_sends(ue, error_indication(amf_id_of(ue), ran_id_of(ue), kUnknownLocalId));
      rrc_gets<ContextReleaseCommand>();
    }
    return ue;
  }
  Pdu make(size_t message, UeKey ue) const {
    const Octets transfer = setup_request_transfer(1);
    switch (message) {
      case 0:
        return about(ue, kInitiating, procedure::kDownlinkNas, kIgnore,
                     {{ie::kNasPdu, kReject, nas({0x7E})}});
      case 1:
        return context_setup_request(ue);
      case 2:
        return release_command(ue);
      case 3:
        return about(ue, kInitiating, procedure::kContextModification, kReject, {});
      case 4:
        return about(ue, kInitiating, procedure::kSessionSetup, kReject,
                     {{ie::kSessionsSetup, kReject, sessions_to_set_up({{2, transfer}})}});
      case 5:
        return about(ue, kInitiating, procedure::kSessionRelease, kReject,
                     {{ie::kSessionsRelease, kReject,
                       session_list({{1, cause_transfer(kNasNormalRelease)}})}});
      case 6:
        return about(ue, kInitiating, procedure::kSessionModify, kReject,
                     {{ie::kSessionsModify, kReject,
                       sessions_to_modify({{1, modify_request_transfer({2}, {}, {})}})}});
      default:
        return about(ue, kInitiating, procedure::kCapabilityCheck, kReject, {});
    }
  }
};

TEST_P(NgapUeSweep, Reaction) {
  amf.listen();
  set_up_ng();
  const auto [state, message] = GetParam();
  const UeKey ue = enter(kUeStates[state].name);
  EXPECT_EQ(reaction(stream_of(ue), make(message, ue)), kUeStates[state].reactions[message]);
  // Whatever it was, the UE can be released and N2 goes on.
  if (rrc.knows(ue)) {
    amf_sends(ue, release_command(ue));
    run_quietly();
    rrc.answer_all();
    EXPECT_FALSE(rrc.knows(ue));
  }
  run_quietly();
  amf.received.clear();
  attach(4, 2);
}

INSTANTIATE_TEST_SUITE_P(All, NgapUeSweep,
                         testing::Combine(testing::Range(size_t{0}, std::size(kUeStates)),
                                          testing::Range(size_t{0}, std::size(kUeMessages))),
                         [](const auto& test) {
                           return std::string(kUeStates[std::get<0>(test.param)].name) +
                                  kUeMessages[std::get<1>(test.param)];
                         });

// --- Messages about the interface -------------------------------------------------------------

struct InterfaceMessage {
  const char* name;
  char before_setup, ready;
};
constexpr InterfaceMessage kInterfaceMessages[] = {
    {"NgSetupResponse", 'r', '-'},        {"NgSetupFailure", '-', '-'},
    {"AmfConfigurationUpdate", 'f', 'a'}, {"NgReset", 'e', 'a'},
    {"NgResetAcknowledge", '-', '-'},     {"ErrorIndication", '-', '-'},
    {"AmfStatusIndication", 'e', 'r'},    {"OverloadStart", 'e', 'r'},
    {"OverloadStop", 'e', 'r'},           {"Paging", 'e', 'r'}};

class NgapInterfaceSweep : public NgapSweep,
                           public testing::WithParamInterface<std::tuple<bool, size_t>> {
 protected:
  Pdu make(size_t message) const {
    const Ie why{ie::kCause, kIgnore, cause(kOverloadedAmf)};
    switch (message) {
      case 0:
        return setup_response();
      case 1:
        return {kUnsuccessful, procedure::kNgSetup, kReject, {why}};
      case 2:
        return {kInitiating, procedure::kAmfConfigurationUpdate, kReject, {}};
      case 3:
        return {kInitiating,
                procedure::kNgReset,
                kReject,
                {why, {ie::kResetType, kReject, reset_all()}}};
      case 4:
        return {kSuccessful, procedure::kNgReset, kReject, {}};
      case 5:
        return error_indication({}, {}, kSemantic);
      case 6: {
        Per guami;
        guami.number(0, 1).bits(0, 4);
        put_guami(guami, kPlmn, 0x81, 0x201, 0x21);
        return {kInitiating,
                procedure::kAmfStatusIndication,
                kIgnore,
                {{ie::kUnavailable, kReject, guami.done()}}};
      }
      case 7:
        return {kInitiating, procedure::kOverloadStart, kIgnore, {}};
      case 8:
        return {kInitiating, procedure::kOverloadStop, kReject, {}};
      default: {
        Per identity;
        identity.bits(0, 1).bits(0, 2).bits(1, 10).bits(2, 6).number(3, 4);
        return {kInitiating,
                procedure::kPaging,
                kIgnore,
                {{ie::kPagingIdentity, kIgnore, identity.done()}}};
      }
    }
  }
};

TEST_P(NgapInterfaceSweep, Reaction) {
  amf.listen();
  const auto [ready, message] = GetParam();
  ready ? set_up_ng() : static_cast<void>(next());
  const InterfaceMessage& expected = kInterfaceMessages[message];
  EXPECT_EQ(reaction(0, make(message)), ready ? expected.ready : expected.before_setup);
  // Only a failed setup ends the association.
  EXPECT_EQ(amf.connected(), ready || message != 1);
}

INSTANTIATE_TEST_SUITE_P(All, NgapInterfaceSweep,
                         testing::Combine(testing::Bool(),
                                          testing::Range(size_t{0}, std::size(kInterfaceMessages))),
                         [](const auto& test) {
                           return std::string(kInterfaceMessages[std::get<1>(test.param)].name) +
                                  (std::get<0>(test.param) ? "Ready" : "BeforeSetup");
                         });

}  // namespace
}  // namespace gstack::ran::ngap::test
