#include "radio/file/sigmf.h"

#include <gtest/gtest.h>
#include <stdlib.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace gstack::radio {
namespace {

constexpr double kRate = 23'040'000;

class SigmfTest : public testing::Test {
 protected:
  void SetUp() override {
    std::string name = testing::TempDir() + "gstack_sigmf_XXXXXX";
    ASSERT_NE(mkdtemp(name.data()), nullptr);
    dir_ = name;
  }
  void TearDown() override { std::filesystem::remove_all(dir_); }

  // A dataset with the samples {0, -1}, {1, -2}, ...
  void write_data(size_t bytes) {
    std::ofstream file(dir_ + "/x.sigmf-data", std::ios::binary);
    for (size_t k = 0; k < bytes; ++k) {
      const auto n = static_cast<int16_t>(k / 4);
      const auto word = static_cast<uint16_t>(k % 4 < 2 ? n : -1 - n);
      file.put(static_cast<char>(k % 2 == 0 ? word & 0xFF : word >> 8));
    }
  }
  void write_meta(std::string_view text) { std::ofstream(dir_ + "/x.sigmf-meta") << text; }
  void write_meta(const std::string& global, const std::string& captures) {
    write_meta(R"({"global": {"core:datatype": "ci16_le", "core:version": "1.2.6")" + global +
               R"(}, "captures": [)" + captures + R"(], "annotations": []})");
  }

  Result<Recording> open() { return Recording::open(dir_ + "/x", kRate, false); }
  std::string problem() {
    const Result<Recording> recording = open();
    if (recording) return "";
    const std::string& message = recording.error().message;
    EXPECT_TRUE(message.starts_with(dir_)) << message;
    return message.substr(dir_.size() + 1);
  }
  std::vector<std::vector<int64_t>> segments() {  // first, count, time
    const Result<Recording> recording = open();
    EXPECT_TRUE(recording) << recording.error().message;
    std::vector<std::vector<int64_t>> all;
    if (!recording) return all;
    for (const RecordingSegment& s : recording.value().segments()) {
      all.push_back({s.first, s.count, s.time});
    }
    return all;
  }
  using Segments = std::vector<std::vector<int64_t>>;

  std::string dir_;
};

TEST_F(SigmfTest, NamesOfARecording) {
  EXPECT_EQ(recording_base("a/b.sigmf-meta"), "a/b");
  EXPECT_EQ(recording_base("a/b.sigmf-data"), "a/b");
  EXPECT_EQ(recording_base("a/b.c"), "a/b.c");
}

// The metadata of the specification's examples (SigMF v1.2.6, Global Object and Captures Array),
// with the datatype of this driver.
TEST_F(SigmfTest, ReadsLittleEndianInterleavedSamples) {
  write_data(4000);
  write_meta(R"(, "core:sample_rate": 23040000.0, "core:author": "caf\u00e9", "ext:x": {"y": [1]})",
             R"({"core:sample_start": 0, "core:frequency": 3489420000})");
  const Recording recording = open().value();
  ASSERT_EQ(recording.samples().size(), 1000U);
  EXPECT_EQ(recording.samples()[0], (cs16{0, -1}));
  EXPECT_EQ(recording.samples()[999], (cs16{999, -1000}));
  EXPECT_EQ(segments(), (Segments{{0, 1000, 0}}));
}

TEST_F(SigmfTest, GlobalIndexMarksLostSamples) {
  write_data(4000);
  write_meta("", R"({"core:sample_start": 0, "core:global_index": 0},
                    {"core:sample_start": 500, "core:global_index": 1000})");
  EXPECT_EQ(segments(), (Segments{{0, 500, 0}, {500, 500, 1000}}));
}

TEST_F(SigmfTest, CapturesAreOptionalAndMayPointBeyondTheEnd) {
  write_data(4000);
  write_meta("", "");
  EXPECT_EQ(segments(), (Segments{{0, 1000, 0}}));
  write_meta("", R"({"core:sample_start": 100}, {"core:sample_start": 1000},
                    {"core:sample_start": 5000})");
  EXPECT_EQ(segments(), (Segments{{100, 900, 100}}));
}

TEST_F(SigmfTest, IndicesCountFromTheOffset) {
  write_data(4000);
  write_meta(R"(, "core:offset": 7000)", R"({"core:sample_start": 7000},
             {"core:sample_start": 7600, "core:global_index": 9000})");
  EXPECT_EQ(segments(), (Segments{{0, 600, 7000}, {600, 400, 9000}}));
  write_meta(R"(, "core:offset": 7000)", R"({"core:sample_start": 0})");
  EXPECT_EQ(problem(), "x.sigmf-meta: core:sample_start is not in ascending order");
}

TEST_F(SigmfTest, RejectsWhatItCannotPlay) {
  EXPECT_EQ(problem(), "x.sigmf-meta: cannot be read");
  write_meta("", "");
  EXPECT_EQ(problem(), "x.sigmf-data: No such file or directory");
  write_data(0);
  EXPECT_EQ(problem(), "x.sigmf-data: no samples");
  write_data(4002);
  EXPECT_EQ(problem(), "x.sigmf-data: not a whole number of samples");
  write_data(4000);

  write_meta(
      R"({"global": {"core:datatype": "cf32_le", "core:version": "1.2.6"}, "captures": []})");
  EXPECT_EQ(problem(), "x.sigmf-meta: core:datatype is cf32_le; only ci16_le is supported");
  write_meta(R"({"global": {"core:datatype": "ci16_le"}, "captures": []})");
  EXPECT_EQ(problem(), "x.sigmf-meta: core:version or core:datatype is missing");
  write_meta(R"({"captures": []})");
  EXPECT_EQ(problem(), "x.sigmf-meta: no 'global' object");
  write_meta("[]");
  EXPECT_EQ(problem(), "x.sigmf-meta: no 'global' object");
  write_meta(R"({"global": {"core:datatype": "ci16_le", "core:version": "1.2.6"}})");
  EXPECT_EQ(problem(), "x.sigmf-meta: no 'captures' array");
  write_meta(R"({"global": )");
  EXPECT_TRUE(problem().starts_with("x.sigmf-meta:1: "));

  write_meta(R"(, "core:sample_rate": 30720000)", "");
  EXPECT_EQ(problem(), "x.sigmf-meta: core:sample_rate is 30720000, not the one of the cell");
  write_meta(R"(, "core:num_channels": 2)", "");
  EXPECT_EQ(problem(), "x.sigmf-meta: more than one channel");
  write_meta(R"(, "core:metadata_only": true)", "");
  EXPECT_NE(problem(), "");
  write_meta(R"(, "core:trailing_bytes": 8)", "");
  EXPECT_EQ(problem(), "x.sigmf-meta: the dataset is not a conforming one");
  write_meta("", R"({"core:sample_start": 0, "core:header_bytes": 4})");
  EXPECT_EQ(problem(), "x.sigmf-meta: the dataset is not a conforming one");

  write_meta("", R"({"core:sample_start": 10}, {"core:sample_start": 5})");
  EXPECT_EQ(problem(), "x.sigmf-meta: core:sample_start is not in ascending order");
  write_meta("",
             R"({"core:sample_start": 0, "core:global_index": 1000}, {"core:sample_start": 5})");
  EXPECT_EQ(problem(), "x.sigmf-meta: core:global_index: the captures overlap");
  write_meta("", R"({"core:sample_start": 9223372036854775807})");
  EXPECT_EQ(problem(), "x.sigmf-meta: an index of a capture is out of range");
  write_meta("", R"({"core:global_index": 5})");
  EXPECT_NE(problem(), "");
  write_meta("", R"({"core:sample_start": 1000})");
  EXPECT_EQ(problem(), "x.sigmf-data: no capture has samples");
}

TEST_F(SigmfTest, WrittenMetadataCanBeRead) {
  write_data(400);
  ASSERT_TRUE(write_metadata(dir_ + "/x", kRate, 3'489'420'000, 11'520));
  EXPECT_EQ(segments(), (Segments{{0, 100, 11'520}}));
  EXPECT_FALSE(write_metadata(dir_ + "/missing/x", kRate, 0, 0));
}

// JSON numbers, with all digits.
TEST_F(SigmfTest, NumbersAreWrittenWithoutLoss) {
  write_data(4);
  ASSERT_TRUE(write_metadata(dir_ + "/x", 23'040'000, 3'489'420'000.5, 0));
  std::ifstream file(dir_ + "/x.sigmf-meta");
  const std::string text{std::istreambuf_iterator<char>(file), {}};
  EXPECT_NE(text.find("\"core:sample_rate\": 23040000,"), std::string::npos) << text;
  EXPECT_NE(text.find("\"core:frequency\": 3489420000.5"), std::string::npos) << text;
}

}  // namespace
}  // namespace gstack::radio
