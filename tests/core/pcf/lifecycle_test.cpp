// Life cycles of calls against an SMF that works on the changes one after the other, refuses some,
// loses flows and reports late: every short sequence of a few steps, and long random ones of all.
// At the end the rules in force must be those that the P-CSCF asked for last, or the PCF must know
// that they are not.

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "core/pcf/pcf.h"
#include "tests/core/fakes/fake_core.h"
#include "tests/core/pcf/support.h"

namespace gstack::core::pcf::test {
namespace {

// Remote port, UL rate, DL rate, UL open, DL open
using Form = std::tuple<uint16_t, uint64_t, uint64_t, bool, bool>;
using Forms = std::set<Form>;

// What the P-CSCF says about one component
enum class Kind : uint8_t { call, hold, mux, refused, no_address, missing };
constexpr int kKinds = 6;

// The second component has its ports 10 higher, so that its rules can be told from the others.
constexpr uint16_t port_offset(uint32_t number) { return number == 1 ? 0 : 10; }

// The rules of ims.md 3.3 for the side of A
Forms expected(Kind kind, uint32_t number) {
  const auto rtp = static_cast<uint16_t>(kPortB + port_offset(number));
  const auto rtcp = static_cast<uint16_t>(rtp + 1);
  switch (kind) {
    case Kind::call:
      return {{rtp, 41'000, 42'000, true, true}, {rtcp, 2600, 2600, true, true}};
    case Kind::hold:  // by A
      return {{rtp, 41'000, 42'000, true, false}, {rtcp, 2600, 2600, true, true}};
    case Kind::mux:  // + 600 + 2000
      return {{rtp, 43'600, 44'600, true, true}};
    default:
      return {};
  }
}

MediaComponent described(Kind kind, uint32_t number) {
  const std::string a = number == 1 ? kSdpA : replaced(kSdpA, "49152", "49162");
  const std::string b = number == 1 ? kSdpB : replaced(kSdpB, "50000", "50010");
  Sdp sdp{a, b};
  if (kind == Kind::hold) {
    sdp = {with(a, {"a=sendonly"}), with(b, {"a=recvonly"})};
  } else if (kind == Kind::mux) {
    sdp = {with(a, {"a=rtcp-mux"}), with(b, {"a=rtcp-mux"})};
  } else if (kind == Kind::refused) {
    sdp.answer = replaced(kSdpB, "50000", "0");
  }
  MediaComponent out = kind == Kind::no_address ? held_component(Side::a, kIpB, number)
                                                : component(Side::a, sdp, number);
  for (FlowDescription& flow : out.sub_components[0].flows) {
    flow.src_port = static_cast<uint16_t>(flow.src_port + port_offset(number));
    flow.dst_port = static_cast<uint16_t>(flow.dst_port + port_offset(number));
  }
  return out;
}

class Smf final : public SmPolicySink {
 public:
  explicit Smf(EventQueue& events) : events_(events) {}
  void set_control(SmPolicyControl* control) { control_ = control; }
  void apply_rules(const PduSessionKey& key, const PccRuleDelta& delta) override {
    ASSERT_EQ(key, key_);
    ASSERT_FALSE(delta.install.empty() && delta.remove.empty());
    for (const PccRule& rule : delta.install) {
      owner_.emplace(rule.id.value, caller);
    }
    for (const PccRuleId id : delta.remove) {
      ASSERT_TRUE(owner_.contains(id.value)) << "removal of a rule that was never sent";
    }
    queue_.push_back(delta);
    ++changes;
  }
  // Works on the next change; false if there is none.
  bool work(bool accept) {
    if (queue_.empty()) {
      return false;
    }
    const PccRuleDelta delta = std::move(queue_.front());
    queue_.pop_front();
    for (const PccRuleId id : delta.remove) {
      rules_.erase(id.value);
    }
    std::vector<PccRuleId> allocated;
    std::vector<PccRuleId> not_allocated;
    std::vector<PccRuleId> not_modified;
    for (const PccRule& rule : delta.install) {
      if (accept) {
        rules_.insert_or_assign(rule.id.value, rule);
        allocated.push_back(rule.id);
      } else {
        (rules_.contains(rule.id.value) ? not_modified : not_allocated).push_back(rule.id);
      }
    }
    std::set<uint8_t> precedences;
    for (const auto& [id, rule] : rules_) {
      EXPECT_TRUE(precedences.insert(rule.precedence).second) << "the same precedence twice";
    }
    report(std::move(allocated), RuleOutcome::allocated);
    report(std::move(not_allocated), RuleOutcome::allocation_failed);
    report(std::move(not_modified), RuleOutcome::modification_failed);
    return true;
  }
  void lose_all() {
    std::vector<PccRuleId> lost;
    for (const auto& [id, rule] : std::exchange(rules_, {})) {
      lost.push_back({id});
    }
    report(std::move(lost), RuleOutcome::lost);
  }
  void close() {
    queue_.clear();
    rules_.clear();
  }
  Forms rules_of(uint32_t session) const {
    Forms forms;
    for (const auto& [id, rule] : rules_) {
      if (owner_.at(id) == session) {
        forms.emplace(rule.ul.remote_port, rule.mbr.ul, rule.mbr.dl, rule.gate.ul_open,
                      rule.gate.dl_open);
      }
    }
    return forms;
  }
  size_t rule_count() const { return rules_.size(); }

  uint32_t caller = 0;  // the AF session whose request is running
  int changes = 0;

 private:
  void report(std::vector<PccRuleId> rules, RuleOutcome outcome) {
    if (!rules.empty()) {
      events_.post([this, report = RuleReport{std::move(rules), outcome}] {
        control_->rule_report(key_, report);
      });
    }
  }

  const PduSessionKey key_{{"001010000000001"}, 2};
  EventQueue& events_;
  SmPolicyControl* control_ = nullptr;
  std::deque<PccRuleDelta> queue_;
  std::map<uint32_t, PccRule> rules_;   // in force
  std::map<uint32_t, uint32_t> owner_;  // AF session by rule id
};

class Dia final : public AfEventSink {
 public:
  void on_af_event(AppSessionId id, AfEvent event) override {
    EXPECT_FALSE(ended.contains(id.value)) << "an event after the last one";
    if (event != AfEvent::resources_allocated && event != AfEvent::modification_failed) {
      ended.insert(id.value);
    }
  }
  std::set<uint32_t> ended;
};

class World {
 public:
  using Media = std::map<uint32_t, Kind>;

  explicit World(uint32_t seed) : random_(seed) {
    smf_.set_control(&pcf_);
    pcf_.set_policy_sink(&smf_);
    pcf_.set_event_sink(&dia_);
    pcf_.session_established(key_, {"ims", {}, kIpA});
  }

  void create(const Media& media) {
    smf_.caller = next_;
    const Result<AppSessionId> id = pcf_.create(request(media));
    ASSERT_TRUE(id);
    ASSERT_EQ(id.value().value, next_);
    sessions_[next_++] = media;
  }
  void update(uint32_t id, const Media& media) {
    smf_.caller = id;
    // not_found: the AF session has ended
    if (pcf_.update({id}, request(media))) {
      sessions_[id] = media;
    }
  }
  void work(bool accept) { smf_.work(accept); }
  void deliver_reports() { core_.run_events(); }

  // More updates than the SMF gets done, so that changes wait for each other.
  void step() {
    const int action = pick(40);
    if (action < 4) {
      create(pick_media());
    } else if (action < 22) {
      update_any();
    } else if (action < 24) {
      remove();
    } else if (action < 25) {
      end_of_something();
    } else {
      smf_.work(pick(3) != 0);
      if (pick(2) != 0) {
        core_.run_events();
      }
    }
  }

  void check() {
    while (smf_.work(pick(3) != 0) || core_.run_events() != 0) {
    }
    size_t owned = 0;
    for (const uint32_t id : live()) {
      owned += smf_.rules_of(id).size();
    }
    EXPECT_EQ(smf_.rule_count(), owned) << "a rule has outlived its AF session";
    for (const uint32_t id : live()) {
      check_session(id, smf_.rules_of(id));
    }
  }

 private:
  int pick(int count) { return static_cast<int>(random_() % static_cast<uint32_t>(count)); }
  std::vector<uint32_t> live() const {
    std::vector<uint32_t> ids;
    for (const auto& [id, media] : sessions_) {
      if (!dia_.ended.contains(id)) {
        ids.push_back(id);
      }
    }
    return ids;
  }
  std::optional<uint32_t> pick_live() {
    const std::vector<uint32_t> ids = live();
    return ids.empty()
               ? std::nullopt
               : std::optional(ids[static_cast<size_t>(pick(static_cast<int>(ids.size())))]);
  }
  Media pick_media() {
    Media media;
    for (const uint32_t number : {1U, 2U}) {
      media[number] = static_cast<Kind>(pick(kKinds));
    }
    return media;
  }
  static AfSession request(const Media& media) {
    AfSession out{kIpA, "", {}};
    for (const auto& [number, kind] : media) {
      if (kind != Kind::missing) {
        out.media.push_back(described(kind, number));
      }
    }
    return out;
  }

  void update_any() {
    if (const std::optional<uint32_t> id = pick_live()) {
      Media media = sessions_.at(*id);
      for (auto& [number, kind] : media) {
        if (pick(3) == 0) {
          kind = static_cast<Kind>(pick(kKinds));
        }
      }
      update(*id, media);
    }
  }
  void remove() {
    if (const std::optional<uint32_t> id = pick_live()) {
      pcf_.remove({*id});
      sessions_.erase(*id);
    }
  }
  void end_of_something() {
    switch (pick(4)) {
      case 0:
        smf_.close();
        pcf_.session_released(key_);
        pcf_.session_established(key_, {"ims", {}, kIpA});
        break;
      case 1:
        return pcf_.on_ims_state(ImsState::link_lost);
      default:
        smf_.lose_all();
    }
  }

  // The same request once more shows what the PCF believes.
  void check_session(uint32_t id, const Forms& now) {
    const Media& media = sessions_.at(id);
    Forms wanted;
    bool complete = true;  // without an address the rules are those of an earlier request
    for (const auto& [number, kind] : media) {
      wanted.merge(expected(kind, number));
      complete = complete && kind != Kind::no_address;
    }
    EXPECT_FALSE(now.empty() && !wanted.empty()) << "a call without any rule";
    const int before = smf_.changes;
    smf_.caller = id;
    ASSERT_TRUE(pcf_.update({id}, request(media)));
    const int sent = smf_.changes - before;
    if (complete) {
      EXPECT_EQ(sent, now == wanted ? 0 : 1) << "the PCF is wrong about the rules in force";
    }
    while (smf_.work(true) || core_.run_events() != 0) {
    }
    const Forms after = smf_.rules_of(id);
    EXPECT_TRUE(std::includes(after.begin(), after.end(), wanted.begin(), wanted.end()));
    EXPECT_TRUE(!complete || after == wanted);
  }

  std::mt19937 random_;
  const PduSessionKey key_{{"001010000000001"}, 2};
  fakes::FakeCore core_;
  Smf smf_{core_};
  Dia dia_;
  Pcf pcf_{{"ims", {MediaType::audio}}, core_};
  std::map<uint32_t, Media> sessions_;  // last accepted request; without those the test removed
  uint32_t next_ = 1;
};

// One call whose first component is put on hold and resumed while a second one comes and goes
TEST(PcfLifecycle, EveryShortSequence) {
  constexpr int kLength = 5;
  constexpr int kActions = 7;
  const World::Media described_media[] = {{{1, Kind::call}, {2, Kind::missing}},
                                          {{1, Kind::call}, {2, Kind::call}},
                                          {{1, Kind::hold}, {2, Kind::missing}},
                                          {{1, Kind::hold}, {2, Kind::call}}};
  int sequences = kActions;
  for (int i = 1; i < kLength; ++i) {
    sequences *= kActions;
  }
  for (int sequence = 0; sequence < sequences; ++sequence) {
    World world(1);
    world.create(described_media[0]);
    world.work(true);
    world.deliver_reports();
    int rest = sequence;
    for (int i = 0; i < kLength; ++i, rest /= kActions) {
      const int action = rest % kActions;
      if (action < 4) {
        world.update(1, described_media[action]);
      } else if (action < 6) {
        world.work(action == 4);
      } else {
        world.deliver_reports();
      }
    }
    world.check();
    if (HasFailure()) {
      FAIL() << "sequence " << sequence << ", base 7, the lowest digit comes first";
    }
  }
}

TEST(PcfLifecycle, RandomSequences) {
  constexpr uint32_t kSequences = 5000;
  constexpr int kLength = 30;
  for (uint32_t seed = 1; seed <= kSequences; ++seed) {
    World world(seed);
    for (int i = 0; i < kLength; ++i) {
      world.step();
    }
    world.check();
    if (HasFailure()) {
      FAIL() << "seed " << seed;
    }
  }
}

}  // namespace
}  // namespace gstack::core::pcf::test
