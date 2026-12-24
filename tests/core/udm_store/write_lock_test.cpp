#include "core/udm/store/write_lock.h"

#include <gtest/gtest.h>
#include <sys/stat.h>

#include <chrono>
#include <filesystem>
#include <string>
#include <thread>

#include "tests/core/udm_store/child_process.h"
#include "tests/core/udm_store/faulty_vfs.h"
#include "tests/core/udm_store/support.h"

// The locks between processes: the one of gStack for all writers, because of the WAL-reset bug of
// SQLite (sqlite.org/wal.html 11), and those of SQLite against programs that do not know it.
namespace gstack::core {
namespace {

using testing::Child;
using testing::FaultyVfs;
using testing::kOtherSupi;
using testing::kSupi;
using testing::make_subscriber;
using testing::milenage_secrets;
using testing::RawDatabase;
using testing::StoreDirectory;
using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

class Locks : public ::testing::Test {
 protected:
  void SetUp() override { FaultyVfs::install(); }

  Sqn sqn(SubscriberDatabase& store) { return store.aka_record(kSupi, AuthApp::usim).value().sqn; }
  // Runs `body` and expects it to take at least `min` and less than `max`.
  template <class Body>
  void takes(milliseconds min, milliseconds max, Body&& body) {
    const auto start = Clock::now();
    body();
    const auto duration = Clock::now() - start;
    EXPECT_GE(duration, min);
    EXPECT_LT(duration, max);
  }

  const StoreDirectory directory_;
};

TEST_F(Locks, EveryChangeOfTheFilesIsUnderTheLock) {
  const int operations = FaultyVfs::operations();
  const int unlocked = FaultyVfs::unlocked_operations();
  const auto done = [&](const Result<void>& result) {
    ASSERT_TRUE(result) << result.error().message;
    EXPECT_EQ(FaultyVfs::unlocked_operations(), unlocked);
  };
  {
    const auto store = directory_.open();
    EXPECT_EQ(FaultyVfs::unlocked_operations(), unlocked);
    done(store->add(make_subscriber(), milenage_secrets()));
    done(store->change(
        kSupi, [](SubscriberRecord& s) { s.blocked = true; }, milenage_secrets()));
    done(store->add_slice(kSupi, {{2, 1}, false}));
    done(store->change_slice(kSupi, {{2, 1}, true}));
    done(store->add_session(kSupi, internet_session({2, 1})));
    done(store->change_session(kSupi, {2, 1}, "internet",
                               [](SessionRecord& s) { s.data.five_qi = 8; }));
    done(store->remove_session(kSupi, {2, 1}, "internet"));
    done(store->remove_slice(kSupi, {2, 1}));
    done(store->set_ims(make_ims_record(kSupi, "1", 2).value(), {}, {}));
    done(store->write_sqn(kSupi, AuthApp::usim, 0, 1));
    done(store->remove_ims(kSupi));
    ASSERT_TRUE(store->generate_home_key(1, 1));
    done(store->remove_home_key(1));
    done(store->checkpoint());
    done(store->remove(kSupi));
    ASSERT_TRUE(store->subscribers());
  }
  EXPECT_FALSE(std::filesystem::exists(directory_.files().database + "-wal"));  // the last close
  EXPECT_EQ(FaultyVfs::unlocked_operations(), unlocked);
  EXPECT_GT(FaultyVfs::operations(), operations + 40);

  // The count sees writes that do not take the lock.
  RawDatabase(directory_.files().database).run("CREATE TABLE t(x)");
  EXPECT_GT(FaultyVfs::unlocked_operations(), unlocked);
}

TEST_F(Locks, FileOfTheLock) {
  directory_.open();
  struct stat status {};
  ASSERT_EQ(::stat((directory_.files().database + "-lock").c_str(), &status), 0);
  EXPECT_EQ(status.st_mode & 0777, 0600U);
}

// SQLite follows a symbolic link to the database, so the lock must do that too.
TEST_F(Locks, OneLockForEveryNameOfTheDatabase) {
  const std::string& database = directory_.files().database;
  const auto store = directory_.open();
  ASSERT_TRUE(store->add(make_subscriber(), milenage_secrets()));
  const testing::TemporaryDirectory elsewhere;
  std::filesystem::create_symlink(database, elsewhere.file("link.db"));
  std::filesystem::create_symlink("link.db", elsewhere.file("link_to_link.db"));
  std::filesystem::create_symlink(directory_.directory().path(), elsewhere.file("directory"));
  Sqn sqn = 0;
  for (const char* name : {"link.db", "link_to_link.db", "directory/subscribers.db"}) {
    SCOPED_TRACE(name);
    const auto opened = SubscriberDatabase::open(
        {elsewhere.file(name), directory_.files().key_file}, milliseconds(50));
    ASSERT_TRUE(opened) << opened.error().message;
    SubscriberDatabase& linked = *opened.value();
    const auto lock = store::WriteLock::open(database);
    ASSERT_TRUE(lock);
    {
      const auto held = lock.value()->take(milliseconds(0));
      ASSERT_TRUE(held);
      EXPECT_FALSE(linked.write_sqn(kSupi, AuthApp::usim, sqn, sqn + 1));
    }
    ASSERT_TRUE(linked.write_sqn(kSupi, AuthApp::usim, sqn, sqn + 1));
    ++sqn;
    // The other way round: the connection through the link holds the lock during a change.
    bool taken = true;
    const auto try_lock = [&](SubscriberRecord&) {
      taken = static_cast<bool>(lock.value()->take(milliseconds(0)));
    };
    ASSERT_TRUE(linked.change(kSupi, try_lock, {}));
    EXPECT_FALSE(taken);
  }
  EXPECT_FALSE(std::filesystem::exists(elsewhere.file("link.db-lock")));
}

TEST_F(Locks, DiesWithItsHolder) {
  const auto store = directory_.open();
  ASSERT_TRUE(store->add(make_subscriber(), milenage_secrets()));
  const Child child([&](const Child::Report&) {
    const auto other = directory_.open();
    FaultyVfs::stop_at(FaultyVfs::operations() + 1);
    GSTACK_ASSERT(other->write_sqn(kSupi, AuthApp::usim, 0, 100));
  });
  child.wait_for_stop();  // in the middle of the write
  takes(milliseconds(900), milliseconds(3000), [&] {
    const Result<void> written = store->write_sqn(kSupi, AuthApp::usim, 0, 1);
    ASSERT_FALSE(written);
    EXPECT_EQ(written.error().code, Errc::io_error);
    EXPECT_EQ(written.error().message, "the database is locked by another process");
  });
  EXPECT_EQ(sqn(*store), 0U);  // readers do not wait
  child.kill();
  child.wait();
  takes(milliseconds(0), milliseconds(500), [&] {
    const Result<void> written = store->write_sqn(kSupi, AuthApp::usim, 0, 1);
    EXPECT_TRUE(written) << written.error().message;
  });
  EXPECT_EQ(sqn(*store), 1U);
}

TEST_F(Locks, WaitsForTheLock) {
  const auto store = directory_.open();
  ASSERT_TRUE(store->add(make_subscriber(), milenage_secrets()));
  const auto lock = store::WriteLock::open(directory_.files().database);
  ASSERT_TRUE(lock);
  auto held = lock.value()->take(milliseconds(0));
  ASSERT_TRUE(held);
  std::thread release([&] {
    std::this_thread::sleep_for(milliseconds(300));
    held.value().reset();
  });
  takes(milliseconds(200), milliseconds(1000),
        [&] { EXPECT_TRUE(store->write_sqn(kSupi, AuthApp::usim, 0, 1)); });
  release.join();
}

// gstack-subscriber waits longer than the core.
TEST_F(Locks, TimeToWaitIsAnArgument) {
  const auto patient = SubscriberDatabase::open_or_create(directory_.files(), milliseconds(5000));
  ASSERT_TRUE(patient);
  ASSERT_TRUE(patient.value()->add(make_subscriber(), milenage_secrets()));
  const auto hasty = SubscriberDatabase::open(directory_.files(), milliseconds(50));
  ASSERT_TRUE(hasty);
  RawDatabase raw(directory_.files().database);
  raw.run("BEGIN IMMEDIATE");
  takes(milliseconds(40), milliseconds(900),
        [&] { EXPECT_FALSE(hasty.value()->write_sqn(kSupi, AuthApp::usim, 0, 1)); });
  std::thread release([&] {
    std::this_thread::sleep_for(milliseconds(1500));
    raw.run("ROLLBACK");
  });
  takes(milliseconds(1300), milliseconds(5000),
        [&] { EXPECT_TRUE(patient.value()->write_sqn(kSupi, AuthApp::usim, 0, 1)); });
  release.join();
}

// ---- Programs without the lock ----

TEST_F(Locks, WaitsForAWriterThatDoesNotKnowTheLock) {
  const auto store = directory_.open();
  ASSERT_TRUE(store->add(make_subscriber(), milenage_secrets()));
  RawDatabase raw(directory_.files().database);
  raw.run("BEGIN IMMEDIATE; UPDATE subscriber SET blocked = 1");
  std::thread release([&] {
    std::this_thread::sleep_for(milliseconds(300));
    raw.run("COMMIT");
  });
  takes(milliseconds(200), milliseconds(1000),
        [&] { EXPECT_TRUE(store->write_sqn(kSupi, AuthApp::usim, 0, 1)); });
  release.join();
}

// Nobody gets in between the read and the write of a change.
TEST_F(Locks, ChangeHasTheDatabaseForItself) {
  const auto store = directory_.open();
  ASSERT_TRUE(store->add(make_subscriber(), milenage_secrets()));
  RawDatabase raw(directory_.files().database);
  int code = SQLITE_OK;
  const Result<void> changed = store->change(kSupi,
                                             [&](SubscriberRecord& s) {
                                               code = raw.try_run("UPDATE subscriber SET sqn = 7");
                                               s.blocked = true;
                                             },
                                             {});
  ASSERT_TRUE(changed) << changed.error().message;
  EXPECT_EQ(code & 0xFF, SQLITE_BUSY);
  EXPECT_EQ(raw.query("SELECT sqn, blocked FROM subscriber"), "0|1");
}

// The switch to the write-ahead log needs the database for itself.
TEST_F(Locks, SwitchToTheLogWaits) {
  directory_.open();
  const std::string& path = directory_.files().database;
  for (const char* begin :
       {"BEGIN; SELECT count(*) FROM meta", "BEGIN IMMEDIATE", "BEGIN EXCLUSIVE"}) {
    SCOPED_TRACE(begin);
    RawDatabase raw(path);
    // Its COMMIT needs the database for itself too, and the open() below reads now and then.
    raw.query("PRAGMA busy_timeout = 1000");
    ASSERT_EQ(raw.query("PRAGMA journal_mode = DELETE"), "delete");
    raw.query(begin);
    takes(milliseconds(40), milliseconds(1500),
          [&] { EXPECT_FALSE(SubscriberDatabase::open(directory_.files(), milliseconds(50))); });
    std::thread release([&] {
      std::this_thread::sleep_for(milliseconds(300));
      raw.run("COMMIT");
    });
    const auto opened = SubscriberDatabase::open(directory_.files());
    release.join();
    ASSERT_TRUE(opened) << opened.error().message;
    EXPECT_EQ(RawDatabase(path).query("PRAGMA journal_mode"), "wal");
  }
}

// Two processes write and checkpoint as fast as they can. Every success counts once.
TEST_F(Locks, TwoWriters) {
  constexpr uint64_t kEach = 300;
  {
    const auto store = directory_.open();
    ASSERT_TRUE(store->add(make_subscriber(), milenage_secrets()));
    ASSERT_TRUE(store->add(make_subscriber(kOtherSupi), milenage_secrets()));
  }
  const auto write = [&](const Child::Report& report) {
    const auto store = directory_.open();
    for (uint64_t done = 0; done < kEach;) {
      const Sqn from = sqn(*store);
      const Result<void> written = store->write_sqn(kSupi, AuthApp::usim, from, from + 1);
      GSTACK_ASSERT(written || written.error().code == Errc::invalid_state);
      done += written ? 1U : 0U;
      GSTACK_ASSERT(done % 7 != 0 || store->checkpoint());
    }
    report(kEach);
  };
  const Child first(write);
  const Child second(write);
  EXPECT_EQ(first.next(), kEach);
  EXPECT_EQ(second.next(), kEach);
  EXPECT_EQ(first.wait(), 0);
  EXPECT_EQ(second.wait(), 0);
  const auto store = SubscriberDatabase::open(directory_.files());  // runs quick_check
  ASSERT_TRUE(store) << store.error().message;
  EXPECT_EQ(sqn(*store.value()), 2 * kEach);
}

}  // namespace
}  // namespace gstack::core
