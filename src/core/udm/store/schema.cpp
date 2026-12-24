#include "core/udm/store/schema.h"

#include <array>
#include <charconv>

namespace gstack::core::store {
namespace {

Error foreign_database() { return {Errc::invalid_argument, "not a subscriber database of gStack"}; }

Error too_new(int version, int newest) {
  return {Errc::unsupported, "the database has schema version " + std::to_string(version) +
                                 ", this program knows only " + std::to_string(newest)};
}

Result<int64_t> query_integer(Connection& db, const char* sql) {
  Statement statement(db, sql);
  const Result<bool> row = statement.step();
  if (!row) {
    return row.error();
  }
  GSTACK_ASSERT(row.value());
  return statement.integer(0);
}

}  // namespace

Migrations migrations() noexcept {
  static constexpr std::array<const char*, 0> kMigrations{};
  return kMigrations;
}

Result<int> schema_version(Connection& db) {
  const Result<int64_t> objects = query_integer(db, "SELECT count(*) FROM sqlite_schema");
  if (!objects) {
    return objects.error();
  }
  if (objects.value() == 0) {
    return 0;
  }
  const Result<int64_t> meta = query_integer(
      db, "SELECT count(*) FROM sqlite_schema WHERE type = 'table' AND name = 'meta'");
  if (!meta) {
    return meta.error();
  }
  if (meta.value() == 0) {
    return foreign_database();
  }
  Statement statement(db, "SELECT value FROM meta WHERE key = 'schema_version'");
  const Result<bool> row = statement.step();
  if (!row) {
    return row.error();
  }
  const std::string text = row.value() ? statement.text(0) : "";
  int version = 0;
  const char* const end = text.data() + text.size();
  const auto [next, error] = std::from_chars(text.data(), end, version);
  if (error != std::errc() || next != end || version < 1) {
    return foreign_database();
  }
  return version;
}

Result<void> create_schema(Connection& db, const std::string& key_check) {
  return transact(db, Access::write, [&]() -> Result<void> {
    const Result<int> version = schema_version(db);
    if (!version) {
      return version.error();
    }
    if (version.value() != 0) {
      return {};
    }
    if (Result<void> created = db.execute(kSchemaSql); !created) {
      return created;
    }
    Statement insert(db, "INSERT INTO meta VALUES('key_check', ?1)", key_check);
    const Result<int64_t> inserted = insert.run();
    return inserted ? Result<void>() : inserted.error();
  });
}

namespace {

// Runs with foreign_keys off: DROP TABLE, part of every rebuild of a table, would delete the rows
// of the child tables otherwise, and foreign_key_check would not notice.
Result<void> migrate_unchecked(Connection& db, Migrations steps) {
  return transact(db, Access::write, [&]() -> Result<void> {
    // Read again: another process may have migrated while this one waited for the lock.
    const Result<int> version = schema_version(db);
    if (!version) {
      return version.error();
    }
    if (version.value() > newest_version(steps)) {
      return too_new(version.value(), newest_version(steps));
    }
    for (size_t i = static_cast<size_t>(version.value()) - 1; i < steps.size(); ++i) {
      if (Result<void> done = db.execute(steps[i]); !done) {
        return done;
      }
      Statement update(db, "UPDATE meta SET value = ?1 WHERE key = 'schema_version'",
                       std::to_string(i + 2));
      if (const Result<int64_t> updated = update.run(); !updated) {
        return updated.error();
      }
    }
    Statement orphans(db, "PRAGMA foreign_key_check");
    const Result<bool> orphan = orphans.step();
    if (!orphan) {
      return orphan.error();
    }
    if (orphan.value()) {
      return Error{Errc::invalid_state,
                   "the migration leaves rows without their parent in " + orphans.text(0)};
    }
    return {};
  });
}

}  // namespace

Result<void> migrate(Connection& db, Migrations steps) {
  const Result<int> version = schema_version(db);
  if (!version) {
    return version.error();
  }
  GSTACK_ASSERT(version.value() != 0 && "the database has a schema");
  if (version.value() > newest_version(steps)) {
    return too_new(version.value(), newest_version(steps));
  }
  if (version.value() == newest_version(steps)) {
    return {};
  }
  // SQLite ignores this pragma inside of a transaction.
  if (Result<void> off = db.execute("PRAGMA foreign_keys = OFF"); !off) {
    return off;
  }
  Result<void> migrated = migrate_unchecked(db, steps);
  if (Result<void> on = db.execute("PRAGMA foreign_keys = ON"); !on) {
    return on;
  }
  return migrated;
}

}  // namespace gstack::core::store
