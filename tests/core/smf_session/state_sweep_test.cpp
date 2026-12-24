// Every state with every event. The expected reactions are written down from TS 24.501 V17.18.1
// clauses 6.3 to 6.5 and 7, not from the tables of the implementation.

#include <gtest/gtest.h>

#include <array>
#include <functional>
#include <random>
#include <string>
#include <vector>

#include "tests/core/smf_session/support.h"

namespace gstack::core::smf::test {
namespace {

// ---- The tables ----

TEST(StateTables, NoTransitionIsUndefined) {
  for (size_t event = 0; event < kSmEvents; ++event) {
    for (size_t state = 0; state < kSmStates; ++state) {
      const auto from = static_cast<SmState>(state);
      const SmTransition t = transition(from, static_cast<SmEvent>(event));
      SCOPED_TRACE(testing::Message() << "event " << event << " state " << state);
      EXPECT_NE(t.action, SmAction::undefined);
      if (from == SmState::inactive) {
        EXPECT_EQ(t.next, SmState::inactive);  // only a request of the UE makes a session
        continue;
      }
      // Whoever leaves or enters a state does what belongs to it.
      EXPECT_EQ(t.next == SmState::inactive,
                t.action == SmAction::end_session || t.action == SmAction::reject_session);
      EXPECT_EQ(t.next == SmState::inactive_pending && from != SmState::inactive_pending,
                t.action == SmAction::start_release);
      EXPECT_EQ(t.next == SmState::modification_pending && from != SmState::modification_pending,
                t.action == SmAction::start_modification);
      if (from != SmState::establishing) {
        EXPECT_NE(t.next, SmState::establishing);
      }
    }
  }
}

TEST(StateTables, NoTunnelTransitionIsUndefined) {
  for (size_t event = 0; event < kTunnelEvents; ++event) {
    for (size_t state = 0; state < kTunnelStates; ++state) {
      const auto from = static_cast<TunnelState>(state);
      const TunnelTransition t = transition(from, static_cast<TunnelEvent>(event));
      SCOPED_TRACE(testing::Message() << "event " << event << " state " << state);
      EXPECT_NE(t.action, TunnelAction::undefined);
      EXPECT_EQ(t.next == TunnelState::open && from != TunnelState::open,
                t.action == TunnelAction::forward);
      // Downlink packets must not go to a tunnel that is not open.
      if (from == TunnelState::open && t.next != TunnelState::open) {
        EXPECT_NE(t.action, TunnelAction::ignore);
        EXPECT_NE(t.action, TunnelAction::offer_setup);
      }
    }
  }
}

// ---- The behaviour ----

std::string name_of(Bytes n1) {
  // The refusal of a request with an invalid identity repeats it; the decoder does not take it.
  if (n1.size() > 1 && (n1[1] == 0 || n1[1] > 15)) {
    n1[1] = 1;
  }
  const nas::DownlinkSm message = decode(n1);
  const auto with = [](const std::string& name, nas::SmCause cause) {
    return name + "#" + std::to_string(static_cast<int>(cause));
  };
  if (const auto* m = std::get_if<nas::EstablishmentReject>(&message)) {
    return with("EST-REJ", m->cause);
  }
  if (const auto* m = std::get_if<nas::ModificationReject>(&message)) {
    return with("MOD-REJ", m->cause);
  }
  if (const auto* m = std::get_if<nas::ReleaseReject>(&message)) {
    return with("REL-REJ", m->cause);
  }
  if (const auto* m = std::get_if<nas::ReleaseCommand>(&message)) {
    return with("REL-CMD", m->cause);
  }
  if (const auto* m = std::get_if<nas::SmStatus>(&message)) {
    return with("STATUS", m->cause);
  }
  return std::holds_alternative<nas::ModificationCommand>(message) ? "MOD-CMD" : "EST-ACC";
}

std::string name_of(const std::optional<Bytes>& n1, const std::optional<N2SmRequest>& n2) {
  std::string out;
  if (n1) {
    out += " " + name_of(*n1);
  }
  if (n2) {
    constexpr const char* kNames[] = {" SETUP", " MODIFY", " RELEASE"};
    out += kNames[n2->index()];
  }
  return out;
}

// -: the reference is not valid any more; E: establishing; A: active, tunnel open; C: active,
// tunnel closed; M: a voice flow is being added, no answer yet; R: released by the UE, no answer;
// W: active, the gNB has refused to open the tunnel again and the SMF waits
constexpr std::string_view kStarts = "-EACMRW";

struct Bench {
  World world;
  SmContextRef ref;
  UpSessionId up;
};

SmContextRef prepare(World& w, char start) {
  const SmContextRef ref = start == 'E' ? w.establishing(kIms) : w.open(kIms);
  switch (start) {
    case '-':
      w.smf_.release_sm_context(ref, SmReleaseCause::ue_deregistered);
      break;
    case 'C':
      w.deactivate(ref, AnReleaseCause::user_inactivity);
      break;
    case 'M':
      EXPECT_TRUE(w.smf_.modify(ref, add_voice()));
      break;
    case 'R':
      w.uplink(ref, World::release_request(2));
      break;
    case 'W':
      w.deactivate(ref, AnReleaseCause::user_inactivity);
      w.activate(ref);
      w.report(ref, N2SetupFailure{});
      EXPECT_EQ(w.tunnel(ref), TunnelState::refused);
      break;
    default:
      break;
  }
  w.run_events();
  return ref;
}

using Input = std::function<void(Bench&, std::string&)>;

void append(std::string& out, const SmResponse& response) {
  out += name_of(response.n1, response.n2);
  if (response.released) {
    out += " gone";
  }
}
Input n1(const Bytes& message) {
  return [=](Bench& b, std::string& out) { append(out, b.world.uplink(b.ref, message)); };
}
Input n2(N2SmReport report) {
  return [=](Bench& b, std::string& out) { append(out, b.world.report(b.ref, report)); };
}
Input status(nas::SmCause cause, uint8_t pti) { return n1(World::status(cause, pti, 2)); }
Input event(std::function<void(Bench&)> call) {
  return [=](Bench& b, std::string&) { b.world.core_.run_event([&] { call(b); }); };
}

N2SetupResponse setup_response() {
  N2SetupResponse response;
  response.dl = kGnb2;
  response.accepted.push_back(5);
  return response;
}
N2ModifyResponse modify_response() {
  N2ModifyResponse response;
  response.accepted.push_back(2);
  return response;
}
N2Notify notify(Qfi qfi) {
  N2Notify report;
  report.released.push_back({qfi, {0, 22}});
  return report;
}

struct Row {
  const char* name;
  Input input;
  // For -, E, A, C, M, R: the next state (I: inactive), the messages in the answer to the AMF and
  // "gone" if the answer says so; after > every message of its own transfer; "notified" if the AMF
  // learns of the end with sm_context_released()
  const char* expected[6];
  const char* refused = nullptr;  // W; null: as C
  const char* expected_from(size_t start) const {
    return start < 6 ? expected[start] : refused != nullptr ? refused : expected[3];
  }
};

const std::vector<Row>& rows() {
  using enum nas::SmCause;
  using W = World;
  static const std::vector<Row> kRows = {
      // From the UE. PTI 9 is new, 7 that of the ACCEPT and of the RELEASE REQUEST in R, 0 that of
      // the command in M.
      {"establishment request",
       n1(from_hex("2e0209c1ffff")),
       {"I gone", "E EST-REJ#98", "A EST-REJ#98", "A EST-REJ#98", "M EST-REJ#98", "R EST-REJ#98"}},
      {"modification request",
       n1(W::modification_request(2, 9)),
       {"I MOD-REJ#43 gone", "E MOD-REJ#32", "A MOD-REJ#32", "A MOD-REJ#32", "M", "R"}},
      {"release request",
       n1(W::release_request(2, 9)),
       {"I REL-REJ#43 gone", "R REL-CMD#36 RELEASE", "R REL-CMD#36 RELEASE", "R REL-CMD#36",
        "R REL-CMD#36 RELEASE", "R"}},
      {"release complete, 7",
       n1(W::release_complete(2, 7)),
       {"I gone", "E STATUS#47", "A STATUS#47", "A STATUS#47", "M STATUS#47", "R"}},
      {"release complete, 0",
       n1(W::release_complete(2, 0)),
       {"I gone", "E STATUS#47", "A STATUS#47", "A STATUS#47", "M", "R STATUS#47"}},
      {"modification complete, 0",
       n1(W::modification_complete(2, 0)),
       {"I gone", "E STATUS#47", "A STATUS#47", "A STATUS#47", "M", "R STATUS#47"}},
      {"modification complete, 7",
       n1(W::modification_complete(2, 7)),
       {"I gone", "E STATUS#47", "A STATUS#47", "A STATUS#47", "M STATUS#47", "R"}},
      {"command reject, 0",
       n1(W::command_reject(2, 0)),
       {"I gone", "E STATUS#47", "A STATUS#47", "A STATUS#47", "A", "R STATUS#47"}},
      {"command reject, 7",
       n1(W::command_reject(2, 7)),
       {"I gone", "E STATUS#47", "A STATUS#47", "A STATUS#47", "M STATUS#47", "R"}},
      {"status 43",
       status(invalid_pdu_session_identity, 0),
       {"I gone", "I RELEASE gone", "I RELEASE gone", "I gone", "I RELEASE gone", "I gone"}},
      {"status 47, 7",
       status(pti_mismatch, 7),
       {"I gone", "I RELEASE gone", "I RELEASE gone", "I gone", "I RELEASE gone", "I gone"}},
      {"status 47, 0", status(pti_mismatch, 0), {"I gone", "E", "A", "A", "A", "R"}},
      {"status 81, 7", status(invalid_pti, 7), {"I gone", "E", "A", "A", "M", "I gone"}},
      {"status 81, 0", status(invalid_pti, 0), {"I gone", "E", "A", "A", "A", "R"}},
      {"status 96",
       status(invalid_mandatory_information, 9),
       {"I gone", "E", "A", "A", "A", "I gone"}},
      {"status 97",
       status(message_type_not_implemented, 9),
       {"I gone", "E", "A", "A", "A", "I gone"}},
      {"status 98",
       status(message_type_not_compatible_with_state, 0),
       {"I gone", "E", "A", "A", "M", "R"}},
      {"too short", n1(from_hex("2e0200")), {"I gone", "E", "A", "A", "M", "R"}},
      {"reserved PTI", n1(W::release_request(2, 255)), {"I gone", "E", "A", "A", "M", "R"}},
      {"unknown type",
       n1(from_hex("2e0209ff")),
       {"I STATUS#97 gone", "E STATUS#97", "A STATUS#97", "A STATUS#97", "M STATUS#97",
        "R STATUS#97"}},
      {"request without PTI",
       n1(W::release_request(2, 0)),
       {"I STATUS#81 gone", "E STATUS#81", "A STATUS#81", "A STATUS#81", "M STATUS#81",
        "R STATUS#81"}},
      {"release request of another session",
       n1(W::release_request(3, 9)),
       {"I REL-REJ#43 gone", "E REL-REJ#43", "A REL-REJ#43", "A REL-REJ#43", "M REL-REJ#43",
        "R REL-REJ#43"}},
      {"complete of another session",
       n1(W::modification_complete(3, 0)),
       {"I gone", "E", "A", "A", "M", "R"}},

      // 7.3.2 a, b, d
      {"modification request, identity 0",
       n1(from_hex("2e0009c9")),
       {"I MOD-REJ#43 gone", "E MOD-REJ#43", "A MOD-REJ#43", "A MOD-REJ#43", "M MOD-REJ#43",
        "R MOD-REJ#43"}},
      {"release request, identity 16",
       n1(from_hex("2e1009d1")),
       {"I REL-REJ#43 gone", "E REL-REJ#43", "A REL-REJ#43", "A REL-REJ#43", "M REL-REJ#43",
        "R REL-REJ#43"}},
      {"complete, identity 0", n1(from_hex("2e0000cc")), {"I gone", "E", "A", "A", "M", "R"}},

      // From the gNB
      {"setup response", n2(setup_response()), {"I gone", "A", "A", "A", "M", "R"}},
      {"setup response, no default flow",
       n2(N2SetupResponse{kGnb2, {}, {}}),
       {"I gone", "A RELEASE", "A", "A", "M", "R"}},
      {"setup failure", n2(N2SetupFailure{}), {"I gone", "I EST-REJ#26 gone", "A", "A", "M", "R"}},
      {"modify response", n2(modify_response()), {"I gone", "E", "A", "A", "M", "R"}},
      {"modify failure", n2(N2ModifyFailure{}), {"I gone", "E", "A", "A", "A", "R"}},
      {"release response", n2(N2ReleaseResponse{}), {"I gone", "E", "A", "A", "M", "R"}},
      {"notify, other flow", n2(notify(2)), {"I gone", "E", "A", "A", "M", "R"}},
      {"notify, default flow", n2(notify(5)), {"I gone", "E", "A RELEASE", "A", "A RELEASE", "R"}},
      {"notify, released", n2(N2NotifyReleased{}), {"I gone", "A", "A", "A", "A", "R"}},

      // From the AMF
      {"activate",
       [](Bench& b, std::string& out) { append(out, b.world.activate(b.ref)); },
       {"I gone", "A SETUP", "A SETUP", "A SETUP", "A SETUP", "R"}},
      {"deactivate",
       [](Bench& b, std::string& out) { append(out, b.world.deactivate(b.ref)); },
       {"I gone", "A", "A", "A", "A", "R"}},
      {"context released",
       event([](Bench& b) { b.world.smf_.release_sm_context(b.ref, SmReleaseCause::replaced); }),
       {"I", "I", "I", "I", "I", "I"}},
      {"no answer to the paging",
       event([](Bench& b) { b.world.smf_.n1n2_failed(b.ref, N1N2Failure::paging_no_response); }),
       {"I", "I > EST-REJ#26 RELEASE notified", "A", "A", "A", "I notified"}},
      {"NAS message not delivered",
       event([](Bench& b) { b.world.smf_.n1n2_failed(b.ref, N1N2Failure::nas_not_delivered); }),
       {"I", "I > EST-REJ#26 RELEASE notified", "A", "A", "A", "R"}},

      // From the UPF
      {"downlink data",
       event([](Bench& b) { b.world.smf_.on_downlink_data(b.up, 5); }),
       {"I", "E", "A", "A > SETUP", "M", "R"},
       "A"},
      {"downlink data, 2 s",
       [](Bench& b, std::string&) {
         b.world.core_.run_event([&] { b.world.smf_.on_downlink_data(b.up, 5); });
         b.world.pass_seconds(2);
       },
       {"I", "E", "A", "A > SETUP", "M", "R"}},
      {"error indication",
       event([](Bench& b) { b.world.smf_.on_error_indication(b.up); }),
       {"I", "E", "A > RELEASE", "A", "A > RELEASE", "R"}},

      // T3591 and T3592: 16 s
      {"before the timer",
       [](Bench& b, std::string&) { b.world.pass_seconds(15); },
       {"I", "E", "A", "A", "M", "R"}},
      {"timer",
       [](Bench& b, std::string&) { b.world.pass_seconds(17); },
       {"I", "E", "A", "A", "M > MOD-CMD", "R > REL-CMD#36"}},
      {"four expiries",
       [](Bench& b, std::string&) { b.world.pass_seconds(79); },
       {"I", "E", "A", "A", "M > MOD-CMD > MOD-CMD > MOD-CMD > MOD-CMD",
        "R > REL-CMD#36 > REL-CMD#36 > REL-CMD#36 > REL-CMD#36"}},
      {"five expiries",
       [](Bench& b, std::string&) { b.world.pass_seconds(81); },
       {"I", "E", "A", "A", "A > MOD-CMD > MOD-CMD > MOD-CMD > MOD-CMD",
        "I > REL-CMD#36 > REL-CMD#36 > REL-CMD#36 > REL-CMD#36 notified"}},

      // Of the SMF itself
      {"modify",
       event([](Bench& b) { (void)b.world.smf_.modify(b.ref, add_voice(80'000)); }),
       {"I", "E", "M > MOD-CMD MODIFY", "M > MOD-CMD SETUP", "M", "R"}},
      {"release",
       event([](Bench& b) { (void)b.world.smf_.release(b.ref, reactivation_requested); }),
       {"I", "R > REL-CMD#39 RELEASE", "R > REL-CMD#39 RELEASE", "R > REL-CMD#39",
        "R > REL-CMD#39 RELEASE", "R"}},
  };
  return kRows;
}

TEST(StateSweep, EveryStateWithEveryEvent) {
  for (const Row& row : rows()) {
    for (size_t i = 0; i < kStarts.size(); ++i) {
      SCOPED_TRACE(testing::Message() << row.name << " in " << kStarts[i]);
      Bench bench;
      World& w = bench.world;
      bench.ref = prepare(w, kStarts[i]);
      const Session* const session = w.smf_.find(bench.ref);
      bench.up = session != nullptr ? session->up_id : UpSessionId{1};
      w.amf_.transfer_calls.clear();

      std::string messages;
      row.input(bench, messages);
      w.run_events();
      std::string outcome(1, "IEAMR"[static_cast<size_t>(w.state(bench.ref))]);
      outcome += messages;
      for (const auto& call : w.amf_.transfer_calls) {
        outcome += " >" + name_of(call.message.n1, call.message.n2);
        EXPECT_EQ(call.message.on_idle, OnIdle::page);
        EXPECT_EQ(call.message.key, kIms);
      }
      if (!w.amf_.released_calls.empty()) {
        outcome += " notified";
      }
      EXPECT_EQ(outcome, row.expected_from(i));
      if (w.state(bench.ref) == SmState::inactive) {
        w.expect_gone(bench.ref, kIms);
      }
    }
  }
}

// ---- Long random sequences ----

void check_invariants(const World& w) {
  size_t with_resources = 0;
  int64_t timers = 0;
  for (const SmContextRef ref : w.smf_.sessions()) {
    const Session& s = w.session(ref);
    const bool pending =
        s.state == SmState::modification_pending || s.state == SmState::inactive_pending;
    ASSERT_NE(s.state, SmState::inactive);
    ASSERT_EQ(s.procedure.has_value(), pending);
    ASSERT_EQ(s.has_resources, s.state != SmState::inactive_pending);
    ASSERT_EQ(w.pcf_.established(s.key), s.has_resources);
    ASSERT_EQ(w.smf_.find(s.key), &s);
    ASSERT_FALSE(s.flows.empty());
    ASSERT_EQ(s.flows.front().qfi, s.ims ? 5 : 1);
    timers += pending || s.tunnel == TunnelState::refused ? 1 : 0;
    if (s.has_resources) {
      ++with_resources;
      const SessionRules& rules = w.upf_.rules(s.up_id);
      ASSERT_EQ(rules.ue_ip, s.ue_ip);
      ASSERT_EQ(rules.dl.action == DlAction::forward, s.tunnel == TunnelState::open);
      ASSERT_EQ(w.upf_.cn_tunnel(s.up_id).teid, s.cn.teid);
      // A packet that waits while nobody calls the UE would keep the next one from being reported.
      if (s.tunnel == TunnelState::closed) {
        ASSERT_EQ(w.upf_.buffered(s.up_id), 0U);
        ASSERT_FALSE(s.data_waiting);
      }
      ASSERT_TRUE(s.data_waiting || w.upf_.buffered(s.up_id) == 0);
      ASSERT_TRUE(s.late_gnb_answers.empty() || s.tunnel == TunnelState::open);
    }
  }
  ASSERT_EQ(w.upf_.session_count(), with_resources);
  ASSERT_EQ(w.timers_.next_expiry_ns() != INT64_MAX, timers > 0);
}

TEST(StateSweep, RandomSequencesKeepTheModulesInStep) {
  using Ue = FakeAmfN1N2::Ue;
  SmfConfig config = default_config();
  config.dnns[0].pool.prefix_length = 29;  // five addresses: a leak shows soon
  config.dnns[1].pool.prefix_length = 29;
  for (uint32_t seed = 1; seed <= 40; ++seed) {
    SCOPED_TRACE(testing::Message() << "seed " << seed);
    std::mt19937 random(seed);
    const auto pick = [&](size_t n) { return random() % n; };
    Bench bench{World(config), {}, {}};
    World& w = bench.world;
    size_t established = 0;
    for (int step = 0; step < 1500; ++step) {
      const Session* session = w.smf_.find(kIms);
      if (session == nullptr || pick(60) == 0) {
        const SmContextRef old = session != nullptr ? session->ref : SmContextRef{};
        w.smf_.release_sm_context(old, SmReleaseCause::replaced);
        World::Request request;
        request.key = kIms;
        const CreateSmResponse created = w.create(request);
        ASSERT_TRUE(created.ref);
        bench.ref = *created.ref;
        w.accept_setup(bench.ref, {5});
        ++established;
        session = w.smf_.find(kIms);
      }
      bench.up = session->up_id;
      const Row& row = rows()[pick(rows().size())];
      SCOPED_TRACE(testing::Message() << "step " << step << ": " << row.name);
      switch (pick(8)) {
        case 0:
          w.amf_.set_ue(kSupi, std::array{Ue::connected, Ue::idle, Ue::unreachable}[pick(3)]);
          break;
        case 1:
          if (session->has_resources) {
            w.upf_.downlink(session->up_id, {kPcscf});
          }
          break;
        case 2:
          w.accept_setup(bench.ref, {5, 2});
          break;
        default:
          break;
      }
      std::string ignored;
      row.input(bench, ignored);
      w.run_events();
      ASSERT_NO_FATAL_FAILURE(check_invariants(w));
    }
    EXPECT_GT(established, 50U);
    for (const SmContextRef ref : w.smf_.sessions()) {
      w.smf_.release_sm_context(ref, SmReleaseCause::ue_deregistered);
    }
    w.expect_gone(bench.ref, kIms);
  }
}

}  // namespace
}  // namespace gstack::core::smf::test
