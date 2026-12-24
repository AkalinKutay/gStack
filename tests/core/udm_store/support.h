#pragma once

#include <sqlite3.h>
#include <sys/types.h>

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "core/udm/store/store.h"

namespace gstack::core::testing {

Bytes unhex(std::string_view digits);  // spaces are ignored
std::string hex(BytesView octets);
template <size_t N>
SecretBuffer<N> secret(std::string_view digits) {
  SecretBuffer<N> value;
  GSTACK_ASSERT(value.assign(unhex(digits)));
  return value;
}

// A directory of its own that goes away with the object.
class TemporaryDirectory {
 public:
  TemporaryDirectory();
  TemporaryDirectory(const TemporaryDirectory&) = delete;
  TemporaryDirectory& operator=(const TemporaryDirectory&) = delete;
  ~TemporaryDirectory();
  std::string file(std::string_view name) const { return path_ + "/" + std::string(name); }
  const std::string& path() const { return path_; }

 private:
  std::string path_;
};

void write_file(const std::string& path, BytesView octets, mode_t mode);
Bytes read_file(const std::string& path);  // empty if it does not exist
bool contains(BytesView text, BytesView part);

// Direct access past the store.
class RawDatabase {
 public:
  explicit RawDatabase(const std::string& path);
  void run(const std::string& sql);
  int try_run(const std::string& sql);        // SQLite result code
  std::string query(const std::string& sql);  // rows separated by "\n", columns by "|"

 private:
  struct Close {
    void operator()(sqlite3* db) const { sqlite3_close(db); }
  };
  std::unique_ptr<sqlite3, Close> db_;
};

// A key file and a path for a database in one directory.
class StoreDirectory {
 public:
  StoreDirectory();
  const StoreFiles& files() const { return files_; }
  const TemporaryDirectory& directory() const { return directory_; }
  std::unique_ptr<SubscriberDatabase> open() const;  // creates it if there is none

 private:
  TemporaryDirectory directory_;
  StoreFiles files_;
};

inline const Supi kSupi{"001010000000001"};
inline const Supi kOtherSupi{"001010000000002"};
// TS 35.208 V17.0.0 4.3.1, test set 1
inline constexpr std::string_view kK = "465b5ce8b199b49faa5f0a2ee238a6bc";
inline constexpr std::string_view kOpc = "cd63cb71954a9f4e48a5994e37a02baf";
AkaSecrets milenage_secrets();
SubscriberRecord make_subscriber(const Supi& supi = kSupi);

}  // namespace gstack::core::testing
