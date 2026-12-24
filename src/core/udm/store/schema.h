#pragma once

#include <span>
#include <string>

#include "core/udm/store/sqlite.h"

namespace gstack::core::store {

// Text of schema.sql; the build generates its definition.
extern const char* const kSchemaSql;

// migrations[i] takes a database from version i + 1 to i + 2. A migration changes tables only:
// foreign_keys, the transaction and meta.schema_version belong to migrate(). schema.sql always has
// the newest version, so a change of it comes with a migration.
using Migrations = std::span<const char* const>;
Migrations migrations() noexcept;
inline int newest_version(Migrations steps) noexcept { return static_cast<int>(steps.size()) + 1; }

// 0: an empty database. invalid_argument: not a subscriber database
Result<int> schema_version(Connection& db);
// In an empty database; does nothing if another process was faster. key_check: value of the row
// meta.key_check, which shows later whether the key file is the right one (core-network.md 5)
Result<void> create_schema(Connection& db, const std::string& key_check);
// All missing steps in one transaction. invalid_state: rows without their parent, nothing changed;
// unsupported: the database is newer than this program
Result<void> migrate(Connection& db, Migrations steps);

}  // namespace gstack::core::store
