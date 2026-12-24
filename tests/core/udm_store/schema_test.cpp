#include "core/udm/store/schema.h"

#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <optional>
#include <string>

#include "tests/core/udm_store/support.h"

namespace gstack::core::store {
namespace {

using testing::RawDatabase;
using testing::read_file;
using testing::TemporaryDirectory;

constexpr const char* kObjects = "SELECT type, name, sql FROM sqlite_schema ORDER BY name";

// The procedure of SQLite for changes that ALTER TABLE cannot do (lang_altertable.html, 7): the
// new table takes over the rows, then DROP TABLE removes the old one, which has child rows.
constexpr const char* kRebuild =
    "CREATE TABLE new_subscriber(supi TEXT PRIMARY KEY, blocked INTEGER NOT NULL,"
    " note TEXT NOT NULL DEFAULT 'v2') STRICT;"
    "INSERT INTO new_subscriber(supi, blocked) SELECT supi, blocked FROM subscriber;"
    "DROP TABLE subscriber;"
    "ALTER TABLE new_subscriber RENAME TO subscriber;";
constexpr const char* kAddColumn = "ALTER TABLE subscriber ADD COLUMN extra INTEGER DEFAULT 7;";

class Schema : public ::testing::Test {
 protected:
  void SetUp() override {
    RawDatabase raw(path_);
    raw.run("CREATE TABLE before_everything(x); DROP TABLE before_everything");  // makes the file
    db_.emplace(Connection::open(path_, std::chrono::milliseconds(1000)).value());
    ASSERT_TRUE(db_->execute("PRAGMA foreign_keys = ON"));
    ASSERT_TRUE(create_schema(*db_, "check"));
    raw.run(
        "INSERT INTO subscriber(supi, algorithm, k_enc, opc_enc, ue_ambr_dl, ue_ambr_ul)"
        " VALUES('001010000000001', 'milenage', x'00', x'00', 1000, 1000);"
        "INSERT INTO nssai VALUES('001010000000001', 1, 1, 1), ('001010000000001', 2, 1, 0);"
        "INSERT INTO ims_identity(supi, impi, home_domain, auth_app)"
        " VALUES('001010000000001', 'a@b', 'b', 'usim')");
  }

  int foreign_keys() {
    Statement statement(*db_, "PRAGMA foreign_keys");
    EXPECT_TRUE(statement.step());
    return static_cast<int>(statement.integer(0));
  }

  TemporaryDirectory directory_;
  const std::string path_ = directory_.file("test.db");
  std::optional<Connection> db_;
};

TEST_F(Schema, IsTheFile) {
  const TemporaryDirectory other;
  RawDatabase expected(other.file("expected.db"));
  const Bytes sql = read_file(GSTACK_SCHEMA_FILE);
  ASSERT_FALSE(sql.empty());
  expected.run(std::string(sql.begin(), sql.end()));
  EXPECT_EQ(RawDatabase(path_).query(kObjects), expected.query(kObjects));
  // schema.sql must have the version to which the migrations lead.
  EXPECT_EQ(schema_version(*db_).value(), newest_version(migrations()));
}

TEST_F(Schema, SecondCreationDoesNothing) {
  ASSERT_TRUE(create_schema(*db_, "another"));
  EXPECT_EQ(RawDatabase(path_).query("SELECT count(*) FROM nssai"), "2");
  EXPECT_EQ(RawDatabase(path_).query("SELECT value FROM meta WHERE key = 'key_check'"), "check");
}

TEST_F(Schema, MigrationKeepsChildRows) {
  const std::array steps{kRebuild, kAddColumn};
  ASSERT_TRUE(migrate(*db_, steps));
  RawDatabase raw(path_);
  EXPECT_EQ(raw.query("SELECT * FROM subscriber"), "001010000000001|0|v2|7");
  EXPECT_EQ(raw.query("SELECT count(*) FROM nssai"), "2");
  EXPECT_EQ(raw.query("SELECT count(*) FROM ims_identity"), "1");
  EXPECT_EQ(schema_version(*db_).value(), 3);
  EXPECT_EQ(foreign_keys(), 1);
  ASSERT_TRUE(migrate(*db_, steps));  // nothing left to do
  EXPECT_EQ(raw.query("SELECT count(*) FROM subscriber"), "1");
}

TEST_F(Schema, MigrationStartsAtTheVersionOfTheDatabase) {
  ASSERT_TRUE(migrate(*db_, std::array{kAddColumn}));
  // Running the first step again would fail: the column exists.
  ASSERT_TRUE(migrate(*db_, std::array{kAddColumn, "CREATE TABLE third(x) "}));
  EXPECT_EQ(schema_version(*db_).value(), 3);
}

TEST_F(Schema, OrphansStopTheMigration) {
  const std::string before = RawDatabase(path_).query(kObjects);
  const std::array steps{kAddColumn, "DELETE FROM subscriber"};
  const Result<void> migrated = migrate(*db_, steps);
  ASSERT_FALSE(migrated);
  EXPECT_EQ(migrated.error().code, Errc::invalid_state);
  RawDatabase raw(path_);
  EXPECT_EQ(raw.query(kObjects), before);
  EXPECT_EQ(raw.query("SELECT count(*) FROM subscriber"), "1");
  EXPECT_EQ(schema_version(*db_).value(), 1);
  EXPECT_EQ(foreign_keys(), 1);
}

TEST_F(Schema, FailingStepUndoesAll) {
  const std::string before = RawDatabase(path_).query(kObjects);
  const std::array steps{kAddColumn, "CREATE TABLE a(x); SELECT * FROM no_such_table"};
  const Result<void> migrated = migrate(*db_, steps);
  ASSERT_FALSE(migrated);
  EXPECT_EQ(migrated.error().code, Errc::io_error);
  EXPECT_EQ(RawDatabase(path_).query(kObjects), before);
  EXPECT_EQ(schema_version(*db_).value(), 1);
  EXPECT_EQ(foreign_keys(), 1);
}

TEST_F(Schema, NewerDatabaseIsRefused) {
  RawDatabase(path_).run("UPDATE meta SET value = '2' WHERE key = 'schema_version'");
  const Result<void> migrated = migrate(*db_, {});
  ASSERT_FALSE(migrated);
  EXPECT_EQ(migrated.error().code, Errc::unsupported);
}

TEST_F(Schema, VersionIsAWholeNumber) {
  for (const char* wrong : {"", "0", "-1", "1x", " 1", "99999999999999999999"}) {
    RawDatabase(path_).run(std::string("UPDATE meta SET value = '") + wrong +
                           "' WHERE key = 'schema_version'");
    const Result<int> version = schema_version(*db_);
    ASSERT_FALSE(version) << wrong;
    EXPECT_EQ(version.error().code, Errc::invalid_argument);
  }
  RawDatabase(path_).run("DELETE FROM meta");
  EXPECT_FALSE(schema_version(*db_));
}

}  // namespace
}  // namespace gstack::core::store
