#include <gtest/gtest.h>
#include <sys/wait.h>

#include <chrono>
#include <csignal>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <random>
#include <thread>
#include <utility>

#include "tests/core/udm_store/child_process.h"
#include "tests/core/udm_store/faulty_vfs.h"
#include "tests/core/udm_store/support.h"

// An SQN that was used in a vector never comes back: after kill -9 at any point of a write, and
// after a power cut (core-network.md 3.3, 8.3).
namespace gstack::core {
namespace {

using testing::Child;
using testing::FaultyVfs;
using testing::kSupi;
using testing::make_subscriber;
using testing::milenage_secrets;
using testing::RawDatabase;
using testing::StoreDirectory;
using testing::TemporaryDirectory;

Sqn stored_sqn(SubscriberDatabase& store, AuthApp app = AuthApp::usim) {
  const Result<AkaRecord> record = store.aka_record(kSupi, app);
  EXPECT_TRUE(record) << (record ? "" : record.error().message);
  return record ? record.value().sqn : 0;
}

// The next SQN, on disk before it counts as used.
void use_next(SubscriberDatabase& store, const Child::Report& used) {
  const Result<AkaRecord> record = store.aka_record(kSupi, AuthApp::usim);
  GSTACK_ASSERT(record);
  const Sqn next = record.value().sqn + 1;
  GSTACK_ASSERT(store.write_sqn(kSupi, AuthApp::usim, next - 1, next));
  used(next);
}

// As after a crash. What SQLite writes to recover needs the lock of all writers too.
std::unique_ptr<SubscriberDatabase> reopen(const StoreDirectory& directory, bool create = false) {
  const int unlocked = FaultyVfs::unlocked_operations();
  auto store = create ? SubscriberDatabase::open_or_create(directory.files())
                      : SubscriberDatabase::open(directory.files());  // runs quick_check
  EXPECT_TRUE(store) << (store ? "" : store.error().message);
  EXPECT_EQ(FaultyVfs::unlocked_operations(), unlocked);
  return store ? std::move(store).value() : nullptr;
}

TEST(Durability, KillAtAnyTime) {
  const StoreDirectory directory;
  ASSERT_TRUE(directory.open()->add(make_subscriber(), milenage_secrets()));
  std::mt19937 random(1);  // the same delays in every run
  std::uniform_int_distribution<int> delay_us(0, 15'000);
  Sqn highest = 0;
  for (int round = 0; round < 40; ++round) {
    SCOPED_TRACE(round);
    const Child child([&](const Child::Report& used) {
      auto store = SubscriberDatabase::open(directory.files());
      GSTACK_ASSERT(store);
      for (;;) {
        use_next(*store.value(), used);
      }
    });
    ASSERT_TRUE(child.next());  // it is writing now
    std::this_thread::sleep_for(std::chrono::microseconds(delay_us(random)));
    child.kill();
    const int status = child.wait();
    ASSERT_TRUE(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);
    Sqn used = highest + 1;  // the first report, read above
    while (const std::optional<uint64_t> number = child.next()) {
      ASSERT_EQ(*number, used + 1);
      used = *number;
    }
    const auto store = reopen(directory);
    ASSERT_NE(store, nullptr);
    const Sqn stored = stored_sqn(*store);
    ASSERT_GE(stored, used);
    ASSERT_LE(stored, used + 1);  // written, but killed before the report
    highest = stored;
  }
}

// Kills the process at every single write and sync, those of the start and of a checkpoint too.
TEST(Durability, KillInEveryOperation) {
  FaultyVfs::install();
  const auto body = [](const StoreDirectory& directory, const Child::Report& used) {
    auto store = SubscriberDatabase::open(directory.files());
    GSTACK_ASSERT(store);
    use_next(*store.value(), used);
    use_next(*store.value(), used);
    GSTACK_ASSERT(store.value()->checkpoint());
    use_next(*store.value(), used);
    use_next(*store.value(), used);
  };
  int operations = 0;
  {
    const StoreDirectory directory;
    ASSERT_TRUE(directory.open()->add(make_subscriber(), milenage_secrets()));
    const int before = FaultyVfs::operations();
    const Child child([&](const Child::Report& used) {
      body(directory, [](uint64_t) {});
      used(static_cast<uint64_t>(FaultyVfs::operations() - before));
    });
    operations = static_cast<int>(child.next().value_or(0));
    ASSERT_EQ(child.wait(), 0);
  }
  ASSERT_GE(operations, 12);  // each SQN: the header of a frame, a page and a sync
  for (int operation = 1; operation <= operations; ++operation) {
    SCOPED_TRACE(operation);
    const StoreDirectory directory;
    ASSERT_TRUE(directory.open()->add(make_subscriber(), milenage_secrets()));
    const Child child([&](const Child::Report& used) {
      FaultyVfs::kill_at(FaultyVfs::operations() + operation);
      body(directory, used);
    });
    Sqn used = 0;
    while (const std::optional<uint64_t> number = child.next()) {
      used = *number;
    }
    const int status = child.wait();
    ASSERT_TRUE(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);
    const auto store = reopen(directory);
    ASSERT_NE(store, nullptr);
    const Sqn stored = stored_sqn(*store);
    ASSERT_GE(stored, used);
    ASSERT_LE(stored, used + 1);
  }
}

// Half a schema, a rollback journal, an empty file: the next open_or_create() finishes the work.
TEST(Durability, KillWhileTheDatabaseIsMade) {
  FaultyVfs::install();
  int operations = 0;
  int journals = 0;
  {
    const StoreDirectory directory;
    const int before = FaultyVfs::operations();
    directory.open();
    operations = FaultyVfs::operations() - before;
  }
  ASSERT_GE(operations, 20);
  for (int operation = 1; operation <= operations; ++operation) {
    SCOPED_TRACE(operation);
    const StoreDirectory directory;
    const Child child([&](const Child::Report&) {
      FaultyVfs::kill_at(FaultyVfs::operations() + operation);
      directory.open();
    });
    const int status = child.wait();
    ASSERT_TRUE(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);
    journals += std::filesystem::exists(directory.files().database + "-journal") ? 1 : 0;
    const auto store = reopen(directory, true);
    ASSERT_NE(store, nullptr);
    const Result<void> added = store->add(make_subscriber(), milenage_secrets());
    ASSERT_TRUE(added) << added.error().message;
  }
  EXPECT_GT(journals, 0);  // SQLite had one to roll back
}

class PowerCut : public ::testing::Test {
 protected:
  void SetUp() override { FaultyVfs::install(); }
  void TearDown() override { FaultyVfs::keep_image(""); }

  Sqn sqn_after_power_cut() {
    // The copy has the same file names: its own syncs must not reach the image.
    FaultyVfs::keep_image("");
    const TemporaryDirectory copy;
    std::filesystem::copy(image_.path(), copy.path());
    Sqn sqn = 0;
    {
      const auto recovered =
          SubscriberDatabase::open({copy.file("subscribers.db"), directory_.files().key_file});
      EXPECT_TRUE(recovered) << (recovered ? "" : recovered.error().message);
      sqn = recovered ? stored_sqn(*recovered.value()) : 0;
    }
    FaultyVfs::keep_image(image_.path());
    return sqn;
  }

  const StoreDirectory directory_;
  const TemporaryDirectory image_;
};

TEST_F(PowerCut, KeepsEverySqnThatWasUsed) {
  FaultyVfs::keep_image(image_.path());
  const auto store = directory_.open();
  ASSERT_TRUE(store->add(make_subscriber(), milenage_secrets()));
  for (Sqn sqn = 1; sqn <= 60; ++sqn) {
    SCOPED_TRACE(sqn);
    ASSERT_TRUE(store->write_sqn(kSupi, AuthApp::usim, sqn - 1, sqn));
    if (sqn % 20 == 0) {
      ASSERT_TRUE(store->checkpoint());
    }
    ASSERT_EQ(sqn_after_power_cut(), sqn);
  }
}

// The image must lose a write that was not synced, or the test above proves nothing.
TEST_F(PowerCut, ImageShowsMissingSyncs) {
  FaultyVfs::keep_image(image_.path());
  ASSERT_TRUE(directory_.open()->add(make_subscriber(), milenage_secrets()));
  RawDatabase careless(directory_.files().database);
  careless.run("PRAGMA synchronous = NORMAL; UPDATE subscriber SET sqn = 5");
  EXPECT_EQ(careless.query("SELECT sqn FROM subscriber"), "5");
  EXPECT_EQ(sqn_after_power_cut(), 0U);
}

TEST(Durability, FailedSyncIsAnError) {
  FaultyVfs::install();
  const StoreDirectory directory;
  const auto store = directory.open();
  ASSERT_TRUE(store->add(make_subscriber(), milenage_secrets()));
  FaultyVfs::fail_syncs(true);
  const Result<void> written = store->write_sqn(kSupi, AuthApp::usim, 0, 1);
  FaultyVfs::fail_syncs(false);
  ASSERT_FALSE(written);
  EXPECT_EQ(written.error().code, Errc::io_error);
  // The connection still works afterwards.
  const Sqn stored = stored_sqn(*store);
  EXPECT_TRUE(store->write_sqn(kSupi, AuthApp::usim, stored, stored + 1));
}

}  // namespace
}  // namespace gstack::core
