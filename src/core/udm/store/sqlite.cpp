#include "core/udm/store/sqlite.h"

namespace gstack::core::store {
namespace {

// "UNIQUE constraint failed: subscriber.supi" -> "subscriber.supi"
std::string failed_columns(sqlite3* db) {
  const std::string message = sqlite3_errmsg(db);
  const size_t colon = message.find(": ");
  return colon == std::string::npos ? message : message.substr(colon + 2);
}

Error to_error(sqlite3* db, int code) {
  switch (code) {
    case SQLITE_CONSTRAINT_UNIQUE:
    case SQLITE_CONSTRAINT_PRIMARYKEY:
      return {Errc::invalid_state, "exists already: " + failed_columns(db)};
    case SQLITE_CONSTRAINT_FOREIGNKEY:
      return {Errc::not_found, "no such subscriber or slice"};
    default:
      break;
  }
  if ((code & 0xFF) == SQLITE_CONSTRAINT) {
    // The text of a CHECK is SQL. The callers check first; this is the last line of defence.
    return {Errc::invalid_argument, "a value is outside of the limits of the database"};
  }
  return {Errc::io_error, std::string("database: ") + sqlite3_errmsg(db)};
}

}  // namespace

void Connection::Close::operator()(sqlite3* db) const noexcept {
  WriteLock::Held held;
  if (checkpoint) {
    if (Result<WriteLock::Held> lock = write_lock->take(wait)) {
      held = std::move(lock).value();
      sqlite3_db_config(db, SQLITE_DBCONFIG_NO_CKPT_ON_CLOSE, 0, nullptr);
    }
  }
  // SQLITE_BUSY would mean a statement that outlives its connection.
  GSTACK_ASSERT(sqlite3_close(db) == SQLITE_OK);
}

Result<Connection> Connection::open(const std::string& path, std::chrono::milliseconds wait) {
  // Ubuntu's SQLite reads "file:..." as a URI and ":memory:" as no file at all.
  const std::string name = path.starts_with('/') ? path : "./" + path;
  sqlite3* raw = nullptr;
  const int code =
      sqlite3_open_v2(name.c_str(), &raw,
                      SQLITE_OPEN_READWRITE | SQLITE_OPEN_NOMUTEX | SQLITE_OPEN_EXRESCODE, nullptr);
  GSTACK_ASSERT(raw != nullptr);  // out of memory
  Handle db(raw, Close{nullptr, wait, false});
  if (code != SQLITE_OK) {
    return Error{Errc::io_error, path + ": " + sqlite3_errmsg(raw)};
  }
  sqlite3_busy_timeout(raw, static_cast<int>(wait.count()));
  // In a database that may not be ours the last one to close must not move the log into the
  // database. The log stays, and the next open() reads it.
  sqlite3_db_config(raw, SQLITE_DBCONFIG_NO_CKPT_ON_CLOSE, 1, nullptr);

  // Not `path`: SQLite has followed a symbolic link and names the -wal file after its target. The
  // lock must have one name too, whatever name the others use.
  const char* const file = sqlite3_db_filename(raw, "main");
  GSTACK_ASSERT(file != nullptr);
  Result<std::unique_ptr<WriteLock>> lock = WriteLock::open(file);
  if (!lock) {
    return lock.error();
  }
  db.get_deleter().write_lock = lock.value().get();
  return Connection(wait, std::move(lock).value(), std::move(db));
}

Result<void> Connection::execute(const char* sql) {
  const int code = sqlite3_exec(db_.get(), sql, nullptr, nullptr, nullptr);
  if (code != SQLITE_OK) {
    return to_error(db_.get(), code);
  }
  return {};
}

void Statement::prepare(const char* sql) {
  sqlite3_stmt* raw = nullptr;
  code_ = sqlite3_prepare_v2(db_, sql, -1, &raw, nullptr);
  statement_.reset(raw);
}

void Statement::bind(int index, int64_t value) {
  check(sqlite3_bind_int64(statement_.get(), index, value));
}
void Statement::bind(int index, const std::optional<int64_t>& value) {
  if (value) {
    bind(index, *value);
  }  // unbound parameters are NULL
}
void Statement::bind(int index, std::string_view value) {
  check(sqlite3_bind_text64(statement_.get(), index, value.data(), value.size(), SQLITE_TRANSIENT,
                            SQLITE_UTF8));
}
void Statement::bind(int index, const Bytes& value) {
  check(sqlite3_bind_blob64(statement_.get(), index, value.data(), value.size(), SQLITE_TRANSIENT));
}
void Statement::bind(int index, const std::optional<Bytes>& value) {
  if (value) {
    bind(index, *value);
  }
}

Result<bool> Statement::step() {
  if (code_ == SQLITE_OK) {
    const int code = sqlite3_step(statement_.get());
    if (code == SQLITE_ROW || code == SQLITE_DONE) {
      return code == SQLITE_ROW;
    }
    code_ = code;
  }
  return to_error(db_, code_);
}

Result<int64_t> Statement::run() {
  for (;;) {
    const Result<bool> row = step();
    if (!row) {
      return row.error();
    }
    if (!row.value()) {
      return int64_t{sqlite3_changes(db_)};
    }
  }
}

Result<int64_t> run_alone(Connection& db, Statement& statement) {
  const Result<WriteLock::Held> lock = db.lock();
  if (!lock) {
    return lock.error();
  }
  return statement.run();
}

std::optional<int64_t> Statement::optional_integer(int column) const {
  if (sqlite3_column_type(statement_.get(), column) == SQLITE_NULL) {
    return std::nullopt;
  }
  return integer(column);
}

std::string Statement::text(int column) const {
  const BytesView octets = blob(column);  // same octets: the database is UTF-8
  return {octets.begin(), octets.end()};
}

BytesView Statement::blob(int column) const {
  const void* const data = sqlite3_column_blob(statement_.get(), column);
  return {static_cast<const uint8_t*>(data),
          static_cast<size_t>(sqlite3_column_bytes(statement_.get(), column))};
}

}  // namespace gstack::core::store
