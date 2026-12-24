#include <gtest/gtest.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <csignal>

#include "core/ausf/ausf_service.h"
#include "core/udm/service/udm_service.h"
#include "tests/core/aka/support.h"

// AUSF, UDM and database together, against the SIM and phone of usim.h.
namespace gstack::core {
namespace {

using ausf::AusfService;
using test::kSnn;
using test::make_sqn;
using test::StoreProxy;
using test::to_bytes;
using test::Usim;
using testing::kSupi;
using udm::UdmService;
using Verdict = Usim::Verdict;

// One start of the core.
struct Core {
  explicit Core(SubscriberStore& store) : udm({"ims"}, store) {}
  UdmService udm;
  AusfService ausf{{}, udm};
};

// A registration of kSupi as the AMF runs it, with one more attempt after a synch failure, which is
// counted. False: the SIM refused twice.
bool authenticate(Core& core, Usim& usim, int& synch_failures) {
  std::optional<ResyncInfo> resync;
  for (int attempt = 0; attempt < 2; ++attempt) {
    const Result<SeAuthVector> vector = core.ausf.authenticate(kSupi, kSnn, resync);
    EXPECT_TRUE(vector);
    const auto& [ctx, rand, autn, hxres_star] = vector.value();
    EXPECT_TRUE(test::separation_bit(autn));
    const Usim::Answer answer = usim.authenticate(rand, autn);
    EXPECT_NE(answer.verdict, Verdict::mac_failure);
    if (answer.verdict == Verdict::accepted) {
      const test::PhoneKeys phone = test::phone_keys(answer, kSnn, rand, autn);
      EXPECT_EQ(test::hres_star(rand, phone.res_star), to_bytes(hxres_star.bytes()));
      const Result<AuthConfirmed> confirmed =
          core.ausf.confirm(ctx, test::fixed<Key128>(phone.res_star));
      EXPECT_TRUE(confirmed);
      EXPECT_EQ(confirmed.value().supi, kSupi);
      EXPECT_EQ(to_bytes(confirmed.value().kseaf.bytes()), phone.kseaf);
      return true;
    }
    ++synch_failures;
    core.ausf.abandon(ctx, AbandonReason::synch_failure);
    resync = ResyncInfo{rand, answer.auts};
  }
  return false;
}

class EndToEnd : public test::AkaTest {
 protected:
  bool authenticate(Core& core) { return core::authenticate(core, usim, synch_failures); }
  int synch_failures = 0;
};

TEST_F(EndToEnd, RegistrationsAcrossRestartsOfTheCore) {
  for (int start = 0; start < 5; ++start) {
    const auto database = directory.open();
    Core core(*database);
    for (int i = 0; i < 20; ++i) {
      ASSERT_TRUE(authenticate(core));
    }
  }
  EXPECT_EQ(synch_failures, 0);
}

// A SIM that was used with another core before, and a database from an old backup
TEST_F(EndToEnd, OneSynchFailureIsEnough) {
  Core core(store);
  usim.accept_up_to(make_sqn(123'456, 7));
  ASSERT_TRUE(authenticate(core));
  EXPECT_EQ(synch_failures, 1);
  ASSERT_TRUE(authenticate(core));
  EXPECT_EQ(synch_failures, 1);
  set_sqn(make_sqn(20));
  ASSERT_TRUE(authenticate(core));
  EXPECT_EQ(synch_failures, 2);
}

// Challenges that never reach the phone, for example those of somebody who repeats its SUCI
TEST_F(EndToEnd, LostChallengesDoNotDisturbTheSim) {
  Core core(store);
  for (int i = 0; i < 100; ++i) {
    ASSERT_TRUE(core.ausf.authenticate(kSupi, kSnn, {}));
  }
  EXPECT_EQ(core.ausf.running(), 100U);
  ASSERT_TRUE(authenticate(core));
  EXPECT_EQ(synch_failures, 0);
}

// ---- kill -9 around the write of the SQN ----

struct Challenge {
  Rand rand;
  Autn autn;
};

// The vectors that a UDM hands out until it is killed at its write number `last`.
std::vector<Challenge> vectors_until_kill(const testing::StoreDirectory& directory, int last,
                                          bool after_write,
                                          const std::optional<ResyncInfo>& resync) {
  std::array<int, 2> ends{};
  GSTACK_ASSERT(::pipe(ends.data()) == 0);
  const pid_t child = ::fork();
  GSTACK_ASSERT(child >= 0);
  if (child == 0) {
    const auto database = directory.open();
    StoreProxy store(*database);
    const auto die = [&] {
      if (store.writes == last) {
        ::raise(SIGKILL);
      }
    };
    (after_write ? store.after_write : store.before_write) = die;
    UdmService udm({"ims"}, store);
    for (;;) {
      const Result<HomeAuthVector> made = udm.get_auth_vector(kSupi, kSnn, resync);
      GSTACK_ASSERT(made);
      const Challenge challenge{made.value().rand, made.value().autn};
      GSTACK_ASSERT(::write(ends[1], &challenge, sizeof challenge) == sizeof challenge);
    }
  }
  ::close(ends[1]);
  std::vector<Challenge> all;
  Challenge challenge;
  while (::read(ends[0], &challenge, sizeof challenge) == sizeof challenge) {
    all.push_back(challenge);
  }
  ::close(ends[0]);
  int status = 0;
  GSTACK_ASSERT(::waitpid(child, &status, 0) == child);
  EXPECT_TRUE(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);
  return all;
}

// SQLite must not have the file open when the process forks, so this opens it for each step.
class Kill : public ::testing::Test {
 protected:
  Kill() {
    EXPECT_TRUE(directory.open()->add(testing::make_subscriber(), testing::milenage_secrets()));
  }
  Sqn seq() const { return directory.open()->aka_record(kSupi, AuthApp::usim).value().sqn / 32; }
  bool authenticate() {
    const auto database = directory.open();
    Core core(*database);
    return core::authenticate(core, usim, synch_failures);
  }

  const testing::StoreDirectory directory;
  Usim usim{test::from_hex(testing::kK), test::from_hex(testing::kOpc)};
  int synch_failures = 0;
};

TEST_F(Kill, AroundTheWrite) {
  for (const bool after_write : {false, true}) {
    for (int last = 1; last <= 5; ++last) {
      SCOPED_TRACE(::testing::Message() << "after_write=" << after_write << " last=" << last);
      const Sqn before = seq();
      const std::vector<Challenge> used = vectors_until_kill(directory, last, after_write, {});
      // The one that was being written was not handed out in either case.
      ASSERT_EQ(used.size(), static_cast<size_t>(last - 1));
      EXPECT_EQ(seq(), before + static_cast<Sqn>(after_write ? last : last - 1));
      for (const Challenge& challenge : used) {
        ASSERT_EQ(usim.authenticate(challenge.rand, challenge.autn).verdict, Verdict::accepted);
      }
      ASSERT_TRUE(authenticate());
    }
  }
  EXPECT_EQ(synch_failures, 0);
}

TEST_F(Kill, DuringResynchronisation) {
  for (const bool after_write : {false, true}) {
    SCOPED_TRACE(after_write);
    usim.accept_up_to(make_sqn(usim.sqn_ms() / 32 + 50'000));
    const auto stale = [&] {
      const auto database = directory.open();
      return UdmService({"ims"}, *database).get_auth_vector(kSupi, kSnn, {}).value();
    }();
    const Usim::Answer answer = usim.authenticate(stale.rand, stale.autn);
    ASSERT_EQ(answer.verdict, Verdict::synch_failure);
    const Sqn before = seq();
    const ResyncInfo resync{stale.rand, answer.auts};
    EXPECT_TRUE(vectors_until_kill(directory, 1, after_write, resync).empty());
    EXPECT_EQ(seq(), after_write ? usim.sqn_ms() / 32 + 1 : before);
    ASSERT_TRUE(authenticate());
  }
  EXPECT_EQ(synch_failures, 1);  // only where the counter had not been written yet
}

}  // namespace
}  // namespace gstack::core
