#pragma once

#include <gtest/gtest.h>
#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

#include "common/log/log.h"
#include "common/rt/thread.h"

namespace gstack::log {

inline rt::ThreadSpec named(std::string name) {
  rt::ThreadSpec spec;
  spec.name = std::move(name);
  return spec;
}

inline std::vector<std::string> read_lines(const std::filesystem::path& path) {
  std::ifstream file(path);
  std::vector<std::string> all;
  for (std::string line; std::getline(file, line);) all.push_back(line);
  return all;
}

// The part behind the time: "[slot -] [PHY] [W] text".
inline std::string without_time(const std::string& line) {
  return line.size() > 27 ? line.substr(27) : line;
}

class LogTest : public testing::Test {
 protected:
  void SetUp() override {
    std::string pattern = (std::filesystem::temp_directory_path() / "gstack-log-XXXXXX").string();
    ASSERT_NE(mkdtemp(pattern.data()), nullptr);
    dir_ = pattern;
    config_.path = (dir_ / "gnb.log").string();
    config_.console = false;
    config_.levels.fill(Level::trace);
  }
  void TearDown() override {
    shutdown();
    std::filesystem::remove_all(dir_);
  }

  // Ends the log and returns its lines without the time.
  std::vector<std::string> finish() {
    shutdown();
    std::vector<std::string> all = read_lines(config_.path);
    for (std::string& line : all) line = without_time(line);
    return all;
  }

  std::filesystem::path dir_;
  Config config_;
};

}  // namespace gstack::log
