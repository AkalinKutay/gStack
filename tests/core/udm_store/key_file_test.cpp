#include "core/udm/store/key_file.h"

#include <gtest/gtest.h>
#include <sys/stat.h>
#include <unistd.h>

#include <filesystem>
#include <string>

#include "tests/core/udm_store/support.h"

namespace gstack::core::store {
namespace {

using testing::hex;
using testing::TemporaryDirectory;
using testing::unhex;
using testing::write_file;

constexpr const char* kKey = "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1eff";

class KeyFile : public ::testing::Test {
 protected:
  void expect_error(const std::string& path, Errc code) {
    const Result<Key256> key = read_key_file(path);
    ASSERT_FALSE(key) << path;
    EXPECT_EQ(key.error().code, code) << key.error().message;
    EXPECT_NE(key.error().message.find(path), std::string::npos);
  }

  TemporaryDirectory directory_;
  const std::string path_ = directory_.file("db.key");
};

TEST_F(KeyFile, OnlyTheOwnerMayUseIt) {
  for (mode_t mode = 0; mode <= 07777; ++mode) {
    if ((mode & 0400) == 0) {
      continue;  // not even readable
    }
    write_file(path_, unhex(kKey), mode);
    const Result<Key256> key = read_key_file(path_);
    const bool narrow = mode == 0600 || mode == 0400;
    ASSERT_EQ(static_cast<bool>(key), narrow) << std::oct << mode;
    if (narrow) {
      EXPECT_EQ(hex(key.value().bytes()), kKey);
    } else {
      ASSERT_EQ(key.error().code, Errc::permission_denied);
    }
    std::filesystem::remove(path_);
  }
}

TEST_F(KeyFile, HasExactly32Octets) {
  for (const size_t size : {0U, 16U, 31U, 33U, 64U, 65U, 5000U}) {
    write_file(path_, Bytes(size, 0x41), 0600);
    expect_error(path_, Errc::invalid_argument);
  }
}

TEST_F(KeyFile, IsARegularFile) {
  expect_error(path_, Errc::not_found);
  expect_error(directory_.path(), Errc::invalid_argument);
  ASSERT_EQ(::mkfifo(path_.c_str(), 0600), 0);
  expect_error(path_, Errc::invalid_argument);
}

TEST_F(KeyFile, ModeIsTheOneOfTheTargetOfALink) {
  write_file(path_, unhex(kKey), 0644);
  const std::string link = directory_.file("link");
  ASSERT_EQ(::symlink(path_.c_str(), link.c_str()), 0);
  expect_error(link, Errc::permission_denied);
  ASSERT_EQ(::chmod(path_.c_str(), 0600), 0);
  EXPECT_TRUE(read_key_file(link));
}

TEST_F(KeyFile, CreateMakesAFileThatFits) {
  const mode_t old_mask = ::umask(0277);  // would leave the owner 0400
  const Result<void> created = create_key_file(path_);
  ::umask(old_mask);
  ASSERT_TRUE(created) << created.error().message;
  struct stat status {};
  ASSERT_EQ(::stat(path_.c_str(), &status), 0);
  EXPECT_EQ(status.st_mode & 07777, 0600U);
  const Result<Key256> key = read_key_file(path_);
  ASSERT_TRUE(key);
  const std::string second = directory_.file("second.key");
  ASSERT_TRUE(create_key_file(second));
  EXPECT_FALSE(read_key_file(second).value() == key.value());
}

TEST_F(KeyFile, CreateReplacesNothing) {
  const auto refused = [&](const std::string& path, Errc code) {
    const Result<void> created = create_key_file(path);
    ASSERT_FALSE(created) << path;
    EXPECT_EQ(created.error().code, code) << created.error().message;
  };
  write_file(path_, unhex(kKey), 0600);
  refused(path_, Errc::invalid_state);
  EXPECT_EQ(hex(read_key_file(path_).value().bytes()), kKey);
  const std::string link = directory_.file("link");  // of nothing: must not make its target
  ASSERT_EQ(::symlink(directory_.file("target").c_str(), link.c_str()), 0);
  refused(link, Errc::invalid_state);
  EXPECT_FALSE(std::filesystem::exists(directory_.file("target")));
  refused(directory_.file("missing/db.key"), Errc::not_found);
}

// A relative path without a directory: the directory to sync is ".".
TEST_F(KeyFile, CreateInTheCurrentDirectory) {
  const std::filesystem::path old = std::filesystem::current_path();
  std::filesystem::current_path(directory_.path());
  const Result<void> created = create_key_file("db.key");
  std::filesystem::current_path(old);
  ASSERT_TRUE(created) << created.error().message;
  EXPECT_TRUE(read_key_file(path_));
}

}  // namespace
}  // namespace gstack::core::store
