#include "tests/core/udm_store/support.h"

#include <sys/stat.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <system_error>
#include <utility>

namespace gstack::core::testing {
namespace {

// The benchmark uses this file too, without GoogleTest.
[[noreturn]] void give_up(const std::string& message) {
  std::fprintf(stderr, "%s\n", message.c_str());
  std::abort();
}

}  // namespace

Bytes unhex(std::string_view digits) {
  std::string clean;
  std::copy_if(digits.begin(), digits.end(), std::back_inserter(clean),
               [](char c) { return c != ' ' && c != '\n'; });
  Bytes octets;
  for (size_t i = 0; i + 1 < clean.size(); i += 2) {
    octets.push_back(static_cast<uint8_t>(std::stoi(clean.substr(i, 2), nullptr, 16)));
  }
  return octets;
}

std::string hex(BytesView octets) {
  constexpr std::string_view kDigits = "0123456789abcdef";
  std::string text;
  for (const uint8_t octet : octets) {
    text += kDigits[octet >> 4];
    text += kDigits[octet & 0xF];
  }
  return text;
}

TemporaryDirectory::TemporaryDirectory() {
  std::string pattern = std::filesystem::temp_directory_path() / "gstack_store_XXXXXX";
  GSTACK_ASSERT(::mkdtemp(pattern.data()) != nullptr);
  path_ = pattern;
}
TemporaryDirectory::~TemporaryDirectory() {
  std::error_code ignored;
  std::filesystem::remove_all(path_, ignored);
}

void write_file(const std::string& path, BytesView octets, mode_t mode) {
  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  file.write(reinterpret_cast<const char*>(octets.data()),
             static_cast<std::streamsize>(octets.size()));
  file.close();
  GSTACK_ASSERT(file.good() && ::chmod(path.c_str(), mode) == 0);
}

Bytes read_file(const std::string& path) {
  std::ifstream file(path, std::ios::binary | std::ios::ate);
  if (!file) {
    return {};
  }
  Bytes octets(static_cast<size_t>(file.tellg()));
  file.seekg(0);
  file.read(reinterpret_cast<char*>(octets.data()), static_cast<std::streamsize>(octets.size()));
  GSTACK_ASSERT(file.good());
  return octets;
}

bool contains(BytesView text, BytesView part) {
  return std::search(text.begin(), text.end(), part.begin(), part.end()) != text.end();
}

RawDatabase::RawDatabase(const std::string& path) {
  sqlite3* raw = nullptr;
  GSTACK_ASSERT(sqlite3_open(path.c_str(), &raw) == SQLITE_OK);
  db_.reset(raw);
}

int RawDatabase::try_run(const std::string& sql) {
  return sqlite3_exec(db_.get(), sql.c_str(), nullptr, nullptr, nullptr);
}

void RawDatabase::run(const std::string& sql) {
  if (try_run(sql) != SQLITE_OK) {
    give_up(std::string(sqlite3_errmsg(db_.get())) + "\n" + sql);
  }
}

std::string RawDatabase::query(const std::string& sql) {
  std::string rows;
  const auto add = [](void* out, int columns, char** values, char**) {
    std::string& text = *static_cast<std::string*>(out);
    text += text.empty() ? "" : "\n";
    for (int i = 0; i < columns; ++i) {
      text += i == 0 ? "" : "|";
      text += values[i] == nullptr ? "NULL" : values[i];
    }
    return 0;
  };
  if (sqlite3_exec(db_.get(), sql.c_str(), add, &rows, nullptr) != SQLITE_OK) {
    give_up(std::string(sqlite3_errmsg(db_.get())) + "\n" + sql);
  }
  return rows;
}

StoreDirectory::StoreDirectory()
    : files_{directory_.file("subscribers.db"), directory_.file("db.key")} {
  Bytes key(32);
  for (size_t i = 0; i < key.size(); ++i) {
    key[i] = static_cast<uint8_t>(0xA0 + i);
  }
  write_file(files_.key_file, key, 0600);
}

std::unique_ptr<SubscriberDatabase> StoreDirectory::open() const {
  auto opened = SubscriberDatabase::open_or_create(files_);
  if (!opened) {
    give_up(opened.error().message);
  }
  return std::move(opened).value();
}

AkaSecrets milenage_secrets() { return {secret<32>(kK), secret<32>(kOpc)}; }

SubscriberRecord make_subscriber(const Supi& supi) {
  SubscriberRecord subscriber;
  subscriber.supi = supi;
  return subscriber;
}

}  // namespace gstack::core::testing
