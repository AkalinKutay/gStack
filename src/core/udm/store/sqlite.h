#pragma once

#include <sqlite3.h>

#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "core/types.h"
#include "core/udm/store/write_lock.h"

namespace gstack::core::store {

// Thin wrapper of SQLite. Errors: invalid_state: the row exists already; not_found: a REFERENCES
// has no parent; invalid_argument: another constraint; io_error: everything else. The messages
// name columns, never values.
class Connection {
 public:
  // The file must exist. wait: how long a write waits for other processes, for the write lock and
  // for the locks of SQLite each. Does not read the database: the first read can already write,
  // because it undoes what a killed process has left, so even that one needs the lock.
  static Result<Connection> open(const std::string& path, std::chrono::milliseconds wait);
  // For a database that turned out to be ours. Without this call closing leaves the log as it is.
  void checkpoint_on_close() noexcept { db_.get_deleter().checkpoint = true; }

  Connection(Connection&&) noexcept = default;
  Connection& operator=(Connection&&) = delete;
  ~Connection() = default;

  // Must be held for every write and checkpoint; transact() and run_alone() take it.
  Result<WriteLock::Held> lock() { return write_lock_->take(wait_); }
  std::chrono::milliseconds wait() const noexcept { return wait_; }

  // Statements without parameters; rows are dropped.
  Result<void> execute(const char* sql);
  bool in_transaction() const noexcept { return sqlite3_get_autocommit(db_.get()) == 0; }
  sqlite3* get() const noexcept { return db_.get(); }

 private:
  struct Close {
    WriteLock* write_lock;
    std::chrono::milliseconds wait;
    bool checkpoint;
    void operator()(sqlite3* db) const noexcept;
  };
  using Handle = std::unique_ptr<sqlite3, Close>;
  Connection(std::chrono::milliseconds wait, std::unique_ptr<WriteLock> write_lock,
             Handle db) noexcept
      : wait_(wait), write_lock_(std::move(write_lock)), db_(std::move(db)) {}

  std::chrono::milliseconds wait_;
  std::unique_ptr<WriteLock> write_lock_;  // outlives db_, which is closed under it
  Handle db_;
};

// The parameters are bound in the order of ?1, ?2, ...; std::nullopt is NULL. The first error, also
// one of the constructor, comes out of step().
class Statement {
 public:
  template <class... Parameters>
  Statement(Connection& db, const char* sql, const Parameters&... parameters) : db_(db.get()) {
    prepare(sql);
    if (code_ == SQLITE_OK) {
      int index = 0;
      (bind(++index, parameters), ...);
    }
  }

  Result<bool> step();    // true: a row is there
  Result<int64_t> run();  // to the end; number of rows changed
  bool busy() const noexcept { return (code_ & 0xFF) == SQLITE_BUSY; }  // why step() failed
  int64_t integer(int column) const { return sqlite3_column_int64(statement_.get(), column); }
  std::optional<int64_t> optional_integer(int column) const;
  std::string text(int column) const;
  BytesView blob(int column) const;  // until the next step()

 private:
  struct Finalize {
    void operator()(sqlite3_stmt* statement) const noexcept { sqlite3_finalize(statement); }
  };
  void prepare(const char* sql);
  void bind(int index, int64_t value);
  void bind(int index, const std::optional<int64_t>& value);
  void bind(int index, std::string_view value);
  void bind(int index, const Bytes& value);
  void bind(int index, const std::optional<Bytes>& value);
  void bind(int index, const Supi& supi) { bind(index, std::string_view(supi.imsi)); }

  void check(int code) {
    if (code_ == SQLITE_OK) {
      code_ = code;
    }
  }

  sqlite3* db_;
  std::unique_ptr<sqlite3_stmt, Finalize> statement_;
  int code_ = SQLITE_OK;
};

// Calls body() for every row; it returns Result<void>.
template <class Body>
Result<void> for_each_row(Statement& statement, Body&& body) {
  for (;;) {
    const Result<bool> row = statement.step();
    if (!row) {
      return row.error();
    }
    if (!row.value()) {
      return {};
    }
    if (Result<void> done = body(); !done) {
      return done;
    }
  }
}

// A single statement that writes; it is a transaction of its own.
Result<int64_t> run_alone(Connection& db, Statement& statement);

// read: all statements see one state of the database. write: takes the locks first, so that what
// the body reads is still true when it writes.
enum class Access : uint8_t { read, write };

// Commits if body() returns a value, rolls back if it returns an error.
template <class Body>
auto transact(Connection& db, Access access, Body&& body) -> decltype(body()) {
  WriteLock::Held held;  // until the COMMIT is done, with the checkpoint that it may include
  if (access == Access::write) {
    Result<WriteLock::Held> lock = db.lock();
    if (!lock) {
      return lock.error();
    }
    held = std::move(lock).value();
  }
  struct Rollback {
    Connection& db;
    ~Rollback() {
      if (db.in_transaction()) {
        sqlite3_exec(db.get(), "ROLLBACK", nullptr, nullptr, nullptr);
      }
    }
  } rollback{db};
  const char* const begin = access == Access::write ? "BEGIN IMMEDIATE" : "BEGIN";
  if (const Result<void> begun = db.execute(begin); !begun) {
    return begun.error();
  }
  auto result = std::forward<Body>(body)();
  if (result) {
    if (const Result<void> committed = db.execute("COMMIT"); !committed) {
      return committed.error();
    }
  }
  return result;
}

}  // namespace gstack::core::store
