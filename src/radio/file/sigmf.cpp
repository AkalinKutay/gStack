#include "radio/file/sigmf.h"

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <bit>
#include <cerrno>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace gstack::radio {
namespace {

static_assert(std::endian::native == std::endian::little);  // the dataset is mapped as it is

constexpr std::string_view kMeta = ".sigmf-meta", kData = ".sigmf-data";
constexpr const char* kVersion = "1.2.6";

Error system_error(const std::string& path, int error) {
  return {error == ENOENT ? Errc::not_found : Errc::io_error,
          path + ": " + std::generic_category().message(error)};
}

struct Metadata {
  std::vector<RecordingSegment> captures;  // sorted, count is not set
};

// Throws YAML::Exception if a value has the wrong type.
Result<Metadata> parse(const std::string& path, double sample_rate_hz) {
  const auto unusable = [&](Errc code, const std::string& reason) {
    return Error{code, path + ": " + reason};
  };
  const YAML::Node root = YAML::LoadFile(path);
  if (!root.IsMap() || !root["global"].IsDefined() || !root["global"].IsMap()) {
    return unusable(Errc::parse_error, "no 'global' object");
  }
  const YAML::Node global = root["global"];
  if (!global["core:version"].IsDefined() || !global["core:datatype"].IsDefined()) {
    return unusable(Errc::parse_error, "core:version or core:datatype is missing");
  }
  if (const auto type = global["core:datatype"].as<std::string>(); type != "ci16_le") {
    return unusable(Errc::unsupported, "core:datatype is " + type + "; only ci16_le is supported");
  }
  if (const YAML::Node n = global["core:num_channels"]; n.IsDefined() && n.as<uint64_t>() != 1) {
    return unusable(Errc::unsupported, "more than one channel");
  }
  if (const YAML::Node n = global["core:metadata_only"]; n.IsDefined() && n.as<bool>()) {
    return unusable(Errc::unsupported, "the recording has no dataset (core:metadata_only)");
  }
  if (global["core:dataset"].IsDefined() || global["core:trailing_bytes"].IsDefined()) {
    return unusable(Errc::unsupported, "the dataset is not a conforming one");
  }
  if (const YAML::Node n = global["core:sample_rate"];
      n.IsDefined() && n.as<double>() != sample_rate_hz) {
    return unusable(Errc::invalid_argument,
                    "core:sample_rate is " + n.as<std::string>() + ", not the one of the cell");
  }

  // An index that cannot be added to a sample count without overflow is not a real one.
  const auto index_of = [&](const YAML::Node& node) -> std::optional<int64_t> {
    const auto index = node.as<int64_t>();
    if (index < 0 || index > std::numeric_limits<int64_t>::max() / 4) return std::nullopt;
    return index;
  };
  int64_t offset = 0;  // index of the first sample in the dataset; other indices are absolute
  if (const YAML::Node n = global["core:offset"]; n.IsDefined()) {
    const std::optional<int64_t> index = index_of(n);
    if (!index) return unusable(Errc::parse_error, "core:offset is out of range");
    offset = *index;
  }
  Metadata metadata;
  const YAML::Node captures = root["captures"];
  if (!captures.IsDefined() || !captures.IsSequence()) {
    return unusable(Errc::parse_error, "no 'captures' array");
  }
  for (const YAML::Node& capture : captures) {
    if (capture["core:header_bytes"].IsDefined()) {
      return unusable(Errc::unsupported, "the dataset is not a conforming one");
    }
    const std::optional<int64_t> start = index_of(capture["core:sample_start"]);
    const YAML::Node global_index = capture["core:global_index"];
    const std::optional<int64_t> time = global_index.IsDefined() ? index_of(global_index) : start;
    if (!start || !time) {
      return unusable(Errc::parse_error, "an index of a capture is out of range");
    }
    const RecordingSegment segment{*start - offset, 0, *time};
    const RecordingSegment before =
        metadata.captures.empty() ? RecordingSegment{0, 0, 0} : metadata.captures.back();
    if (segment.first < before.first) {
      return unusable(Errc::parse_error, "core:sample_start is not in ascending order");
    }
    if (!metadata.captures.empty() && segment.time - before.time < segment.first - before.first) {
      return unusable(Errc::parse_error, "core:global_index: the captures overlap");
    }
    metadata.captures.push_back(segment);
  }
  if (metadata.captures.empty()) metadata.captures.push_back({0, 0, offset});
  return metadata;
}

Result<Metadata> read_metadata(const std::string& path, double sample_rate_hz) {
  try {
    return parse(path, sample_rate_hz);
  } catch (const YAML::BadFile&) {
    return Error{Errc::not_found, path + ": cannot be read"};
  } catch (const YAML::Exception& e) {
    return Error{Errc::parse_error,
                 path + ":" + std::to_string(e.mark.line + 1) + ": " + std::string(e.msg)};
  }
}

std::string number(double value) {
  char text[32];
  const auto [end, status] = std::to_chars(text, text + sizeof(text), value);
  return status == std::errc() ? std::string(text, end) : "0";
}

}  // namespace

std::string recording_base(const std::string& path) {
  for (const std::string_view extension : {kMeta, kData}) {
    if (path.ends_with(extension)) return path.substr(0, path.size() - extension.size());
  }
  return path;
}

Result<Recording> Recording::open(const std::string& path, double sample_rate_hz, bool preload) {
  const std::string base = recording_base(path);
  Result<Metadata> metadata = read_metadata(base + std::string(kMeta), sample_rate_hz);
  if (!metadata) return metadata.error();

  const std::string data = base + std::string(kData);
  const int file = ::open(data.c_str(), O_RDONLY | O_CLOEXEC);
  if (file < 0) return system_error(data, errno);
  struct stat info {};
  void* memory = MAP_FAILED;
  int error = fstat(file, &info) == 0 ? 0 : errno;
  const auto bytes = static_cast<size_t>(info.st_size);
  if (error == 0 && bytes != 0) {
    memory = mmap(nullptr, bytes, PROT_READ, MAP_PRIVATE | (preload ? MAP_POPULATE : 0), file, 0);
    if (memory == MAP_FAILED) error = errno;
  }
  ::close(file);
  if (error != 0) return system_error(data, error);
  if (bytes == 0) return Error{Errc::invalid_argument, data + ": no samples"};

  Recording recording;
  recording.samples_ = {static_cast<const cs16*>(memory), bytes / sizeof(cs16)};
  if (bytes % sizeof(cs16) != 0) {
    return Error{Errc::invalid_argument, data + ": not a whole number of samples"};
  }
  const std::vector<RecordingSegment>& captures = metadata.value().captures;
  const auto total = static_cast<int64_t>(recording.samples_.size());
  for (size_t k = 0; k < captures.size(); ++k) {
    RecordingSegment segment = captures[k];
    const int64_t next = k + 1 < captures.size() ? captures[k + 1].first : total;
    segment.count = std::min(next, total) - segment.first;
    // Captures of samples that do not exist are to be ignored.
    if (segment.count > 0) recording.segments_.push_back(segment);
  }
  if (recording.segments_.empty()) {
    return Error{Errc::invalid_argument, data + ": no capture has samples"};
  }
  return recording;
}

Recording::Recording(Recording&& other) noexcept
    : samples_(std::exchange(other.samples_, {})), segments_(std::move(other.segments_)) {}

Recording& Recording::operator=(Recording&& other) noexcept {
  std::swap(samples_, other.samples_);
  std::swap(segments_, other.segments_);
  return *this;
}

Recording::~Recording() {
  if (samples_.empty()) return;
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast): munmap() takes no pointer to const
  munmap(const_cast<cs16*>(samples_.data()), samples_.size() * sizeof(cs16));
}

Result<void> write_metadata(const std::string& base, double sample_rate_hz, double frequency_hz,
                            int64_t time) {
  const std::string path = base + std::string(kMeta);
  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  file << "{\n"
          "  \"global\": {\n"
          "    \"core:datatype\": \"ci16_le\",\n"
          "    \"core:sample_rate\": "
       << number(sample_rate_hz)
       << ",\n"
          "    \"core:version\": \""
       << kVersion
       << "\",\n"
          "    \"core:recorder\": \"gStack\"\n"
          "  },\n"
          "  \"captures\": [\n"
          "    {\"core:sample_start\": 0, \"core:global_index\": "
       << time << ", \"core:frequency\": " << number(frequency_hz)
       << "}\n"
          "  ],\n"
          "  \"annotations\": []\n"
          "}\n";
  file.close();
  if (!file) return Error{Errc::io_error, path + ": cannot be written"};
  return {};
}

}  // namespace gstack::radio
