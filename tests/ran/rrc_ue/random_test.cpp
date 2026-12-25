#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <map>
#include <random>
#include <set>
#include <string>
#include <vector>

#include "tests/ran/rrc_ue/network.h"

// Many UEs do anything in any order, links break, messages get lost, and the AMF asks for all kinds
// of things meanwhile. The fakes stop at a command that does not fit; whenever a UE has come to
// rest, all ends agree about its bearers, keys and C-RNTI; at the end nothing is left.
namespace gstack::ran::rrc::test {
namespace {

class Chaos {
 public:
  explicit Chaos(uint32_t seed) : random_(seed) {
    net_.ran.stop_recording();
    net_.audits = seed % 4 == 0;  // it takes most of the time
    net_.start();
    for (int i = 0; i < 6; ++i) ues_.push_back({&net_.add_ue()});
  }

  void step() {
    Subscriber& subscriber = ues_[random_() % ues_.size()];
    act(subscriber);
    if (random_() % 3 != 0) net_.run();
    if (random_() % 4 == 0) net_.pass(static_cast<uint32_t>(random_() % 300));
    net_.run();
    answer_releases();
    for (Subscriber& each : ues_) check(each);
    // The vectors of the fakes would grow without an end.
    if (net_.slot.commands.size() > 10'000) net_.slot.commands.clear();
    if (net_.up.commands.size() > 10'000) net_.up.commands.clear();
  }

  void finish() {
    net_.lose_uplink = false;
    net_.run();
    net_.ngap.deliver({kNoUe, ResetUes{true, {}, {}}});
    net_.pass(12'000);
    EXPECT_TRUE(net_.empty());
  }

  std::map<std::string, size_t> done;
  size_t checked = 0;

 private:
  struct Subscriber {
    TestUe* ue;
    std::set<PduSessionId> sessions = {};
  };

  uint32_t pick(uint32_t n) { return static_cast<uint32_t>(random_() % n); }
  void count(const char* what) { ++done[what]; }

  bool at_ngap(const Subscriber& of) const { return net_.ngap.knows(of.ue->key); }
  // The UE can send something on SRB1 or SRB2.
  bool can_talk(const Subscriber& of) const {
    const TestUe& ue = *of.ue;
    if (!ue.connected() || !net_.slot.knows(ue.key) || ue.in_refresh()) return false;
    const auto& at_slot = net_.slot.ue(ue.key);
    return (!at_slot.failed || at_slot.failed == L2Event::RlfCause::Dtx) &&
           at_slot.c_rnti == ue.c_rnti;
  }

  void act(Subscriber& of) {
    TestUe& ue = *of.ue;
    if (!ue.connected() || !net_.slot.knows(ue.key)) {
      count("connect");
      ue.misses_t304 = false;
      ue.next_k_gnb.reset();
      ue.k_gnb[0] = static_cast<uint8_t>(random_());
      ue.mode = Answer::AtOnce;
      ue.connect(pick(10));
      return;
    }
    if (ue.held) return end_hold(of);
    if (ue.in_refresh()) {
      // It gets through, or it does not.
      const auto& at_slot = net_.slot.ue(ue.key);
      const bool waits =
          (at_slot.refresh && at_slot.refresh->rnti == ue.c_rnti) || at_slot.c_rnti == ue.c_rnti;
      ue.misses_t304 = pick(3) == 0;
      if (pick(2) == 0 && waits && !at_slot.failed) {
        count("reach the new C-RNTI");
        return ue.reach_new_c_rnti();
      }
      count("T304");
      return ue.expire_t304();
    }
    if (at_ngap(of) && !net_.ngap.ue(ue.key).context_setup) {
      count("context setup");
      std::vector<SessionSetup> sessions;
      if (pick(2) == 0) sessions.push_back(Network::session(1, {Network::flow(9, 9)}, {1}));
      return net_.context_setup(ue, sessions, {2});
    }
    switch (pick(20)) {
      case 0:
      case 1:
        if (at_ngap(of)) {
          count("setup");
          std::vector<SessionSetup> sessions;
          for (uint32_t i = 0; i <= pick(2); ++i) {
            const auto id = static_cast<PduSessionId>(1 + pick(5));
            sessions.push_back(Network::session(
                id, {Network::flow(9, 9), Network::flow(static_cast<Qfi>(pick(12)), 5)}, {3, id}));
          }
          net_.deliver(ue, SessionSetupRequest{sessions, std::nullopt, {}});
        }
        break;
      case 2:
      case 3:
      case 4:
        if (at_ngap(of)) {
          count("modify");
          SessionModify change{};
          change.id = static_cast<PduSessionId>(1 + pick(5));
          const auto qfi = static_cast<Qfi>(20 + pick(3));
          if (pick(2) == 0) {
            change.add_or_modify = {Network::voice(qfi, 20'000 + pick(60'000))};
          } else {
            change.release = {{qfi, {}}};
          }
          if (pick(3) == 0) change.ambr = Ambr{1 + random_() % 1'000'000, 5};
          change.nas = {4};
          net_.deliver(ue, SessionModifyRequest{{change}});
        }
        break;
      case 5:
        if (at_ngap(of)) {
          count("release of a session");
          net_.deliver(ue,
                       SessionReleaseCommand{{{static_cast<PduSessionId>(1 + pick(5)), {}}}, {5}});
        }
        break;
      case 6:
        if (at_ngap(of)) {
          count("downlink NAS");
          net_.deliver(ue, DownlinkNas{Bytes(1 + pick(200), 6), std::nullopt});
        }
        break;
      case 7:
        if (can_talk(of)) {
          count("uplink NAS");
          ue.send_nas({7});
        }
        break;
      case 8:
        if (at_ngap(of) && !ue.next_k_gnb && net_.ngap.ue(ue.key).context_modifications == 0) {
          count("key of the AMF");
          KeyOctets key{};
          for (uint8_t& octet : key) octet = static_cast<uint8_t>(random_());
          ue.next_k_gnb = key;
          ue.misses_t304 = pick(2) == 0;
          net_.deliver(ue,
                       ContextModificationRequest{key, std::nullopt, std::nullopt, std::nullopt});
        }
        break;
      case 9:
        if (const auto& at_slot = net_.slot.ue(ue.key); !at_slot.failed && !at_slot.refresh) {
          count("link failure");
          net_.fail_link(ue, static_cast<L2Event::RlfCause>(pick(3)));
        }
        break;
      case 10:
        if (net_.slot.ue(ue.key).c_rnti == ue.c_rnti && !net_.slot.ue(ue.key).refresh) {
          count("random access");
          net_.slot.send_c_rnti(ue.c_rnti);
        }
        break;
      case 11:
        if (ue.secured && !ue.drbs.empty()) {
          count("re-establishment");
          net_.lose_uplink = false;
          ue.reestablish();
          if (const auto& at_slot = net_.slot.ue(ue.key);
              pick(4) == 0 && !at_slot.failed && !at_slot.refresh) {
            count("late link failure");  // ran-slot has not read the command yet
            net_.run_cp();
            net_.fail_link(ue, static_cast<L2Event::RlfCause>(pick(3)));
          }
        }
        break;
      case 16:
        if (ue.secured && !ue.drbs.empty()) {
          count("re-establishment without an answer");
          net_.lose_uplink = false;
          ue.deaf = true;
          for (uint32_t i = 0; i <= pick(3); ++i) {
            ue.reestablish();
            if (pick(2) == 0) net_.run();
          }
          net_.run();
          ue.deaf = false;
          ue.reestablish();
        }
        break;
      case 17:
        if (pick(6) == 0) {
          count("stop of the cell");
          if (const auto& at_slot = net_.slot.ue(ue.key);
              at_slot.c_rnti == ue.c_rnti && !at_slot.refresh) {
            net_.slot.send_c_rnti(ue.c_rnti);  // on its way when the cell stops
          }
          net_.rrc->set_radio(false);
          if (pick(2) == 0) net_.run();
          net_.rrc->set_radio(true);
          net_.run();
        }
        break;
      case 12:
        if (net_.up.knows(ue.key) && !net_.up.ue(ue.key).drbs.empty()) {
          count("ran-up event");
          const auto& drbs = net_.up.ue(ue.key).drbs;
          const auto drb = std::next(drbs.begin(), pick(static_cast<uint32_t>(drbs.size())));
          constexpr std::array kTypes{UpEvent::Type::CountThreshold, UpEvent::Type::Activity,
                                      UpEvent::Type::GtpErrorIndication};
          const auto type = kTypes[pick(kTypes.size())];
          UpEvent event{};
          event.type = type;
          event.ue = ue.key;
          event.session = drb->second.session;
          event.drb = drb->first;
          event.count = 11'000;
          net_.up.send_event(event);
        }
        break;
      case 13:
        // The answers of the UE get lost for a while; it notices and asks for its connection.
        net_.lose_uplink = pick(4) == 0;
        break;
      case 18:
        ue.mode = Answer::Held;
        break;
      case 14:
        net_.up_lag = static_cast<int>(pick(4));
        break;
      case 15:
        // Nothing that a UE says unasked for changes anything.
        if (can_talk(of) && net_.state(ue) == UeState::Active) {
          count("garbage");
          Bytes octets(1 + pick(40));
          for (uint8_t& octet : octets) octet = static_cast<uint8_t>(random_());
          ue.send(static_cast<Lcid>(1 + pick(ue.srb2 ? 2 : 1)), octets);
        }
        break;
      default:
        if (at_ngap(of) && !net_.ngap.ue(ue.key).release_commanded && pick(4) == 0) {
          count("release");
          net_.deliver(ue, ContextReleaseCommand{});
        }
        break;
    }
  }

  // The UE answers late, or it refuses the RRCReconfiguration (5.3.5.8.2), or the message has not
  // got through at all.
  void end_hold(Subscriber& of) {
    TestUe& ue = *of.ue;
    ue.mode = Answer::AtOnce;
    const auto& at_slot = net_.slot.ue(ue.key);
    const std::string name = ue.held->name;
    const bool same_cell =
        at_slot.c_rnti == (name == "rrcReestablishment" ? ue.tc_rnti : ue.c_rnti);
    if (same_cell && !at_slot.failed && pick(3) != 0) {
      count("late answer");
      return ue.answer();
    }
    ue.held.reset();
    if (!ue.secured || ue.drbs.empty()) return;
    count(name == "rrcReconfiguration" ? "refusal" : "re-establishment");
    ue.reestablish(name == "rrcReconfiguration" ? 0 : 2);
  }

  void answer_releases() {
    // Also for connections that their UE has given up already
    const auto& requests = net_.ngap.release_requests;
    for (; asked_to_release_ < requests.size(); ++asked_to_release_) {
      to_release_.push_back(requests[asked_to_release_].ue);
    }
    std::erase_if(to_release_, [&](const UeKey& key) {
      if (net_.ngap.knows(key) && !net_.ngap.ue(key).release_commanded) {
        if (pick(3) != 0) return false;
        net_.ngap.deliver({key, ContextReleaseCommand{}});
      }
      return true;
    });
    // Refused: the key never comes into use.
    const auto& results = net_.ngap.context_modifications;
    for (; results_seen_ < results.size(); ++results_seen_) {
      if (results[results_seen_].ok) continue;
      for (Subscriber& of : ues_) {
        if (of.ue->key == results[results_seen_].ue) of.ue->next_k_gnb.reset();
      }
    }
    net_.run();
  }

  void check(Subscriber& of) {
    const TestUe& ue = *of.ue;
    if (net_.state(ue) != UeState::Active || !ue.connected() || ue.in_refresh() ||
        !net_.slot.knows(ue.key)) {
      return;
    }
    const auto& at_slot = net_.slot.ue(ue.key);
    const auto& known = net_.ngap.ue(ue.key);
    if (at_slot.failed || at_slot.refresh || at_slot.arriving || at_slot.c_rnti != ue.c_rnti ||
        known.release_requested || known.release_commanded ||
        net_.ngap.open_requests(ue.key) != 0) {
      return;
    }
    ++checked;
    ASSERT_TRUE(net_.consistent(*of.ue));
  }

  std::mt19937 random_;
  Network net_;
  std::vector<Subscriber> ues_;
  std::vector<UeKey> to_release_;
  size_t asked_to_release_ = 0, results_seen_ = 0;
};

// The sanitizers look at the memory and take ten times as long.
#if defined(__SANITIZE_THREAD__) || defined(__SANITIZE_ADDRESS__)
constexpr uint32_t kSeeds = 8;
#else
constexpr uint32_t kSeeds = 24;
#endif

TEST(Random, NothingIsLostAndNothingIsLeft) {
  // For a long run by hand, or one that has failed: how many of them, and the first one
  const char* const wanted = std::getenv("GSTACK_RRC_UE_SEEDS");  // NOLINT(concurrency-mt-unsafe)
  const uint32_t seeds = wanted != nullptr ? static_cast<uint32_t>(std::stoul(wanted)) : kSeeds;
  const char* const start = std::getenv("GSTACK_RRC_UE_SEED");  // NOLINT(concurrency-mt-unsafe)
  const uint32_t first = start != nullptr ? static_cast<uint32_t>(std::stoul(start)) : 1;
  std::map<std::string, size_t> done;
  size_t checked = 0;
  for (uint32_t seed = first; seed < first + seeds; ++seed) {
    SCOPED_TRACE(seed);
    Chaos chaos(seed);
    for (int i = 0; i < 600; ++i) {
      chaos.step();
      if (HasFatalFailure() || HasNonfatalFailure()) {
        FAIL() << "seed " << seed << ", step " << i;
      }
    }
    chaos.finish();
    for (const auto& [what, n] : chaos.done) done[what] += n;
    checked += chaos.checked;
  }
  for (const auto& [what, n] : done) {
    RecordProperty(what, static_cast<int>(n));
    EXPECT_GT(n, 10U * seeds / 24) << what;
  }
  EXPECT_EQ(done.size(), 21U);
  EXPECT_GT(checked, 1000U * seeds / 24);
}

}  // namespace
}  // namespace gstack::ran::rrc::test
