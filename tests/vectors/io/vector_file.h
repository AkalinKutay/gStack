#pragma once

// Reader of the reference vector files. tests/reference/common/vecfile.py describes the format.
//
//   const auto file = gstack::vectors::VectorFile::open("coding/crc.vec");
//   for (const auto& c : file.cases()) {
//     const std::vector<uint8_t> bits = c["bits"].unpack_bits();
//     EXPECT_EQ(crc(bits), c["crc"].integer()) << c.name();
//   }
//
// Test code only: a missing case or field and a wrong type throw, which GoogleTest reports as the
// failure of the running test.

#include <array>
#include <bit>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>
#include <vector>

#include "common/result.h"
#include "common/types.h"

namespace gstack::vectors {

static_assert(std::endian::native == std::endian::little);

enum class Type : uint32_t { bit = 1, u8, i8, u16, i16, u32, i32, u64, i64, f32, f64, cf32, cf64 };

namespace detail {

// Bytes per element; index 0 is no type and Type::bit is counted separately.
inline constexpr std::array<uint8_t, 14> kTypeSize = {0, 0, 1, 1, 2, 2, 4, 4, 8, 8, 4, 8, 8, 16};

template <class T>
inline constexpr Type kTypeOf = Type{0};
template <>
inline constexpr Type kTypeOf<uint8_t> = Type::u8;
template <>
inline constexpr Type kTypeOf<int8_t> = Type::i8;
template <>
inline constexpr Type kTypeOf<uint16_t> = Type::u16;
template <>
inline constexpr Type kTypeOf<int16_t> = Type::i16;
template <>
inline constexpr Type kTypeOf<uint32_t> = Type::u32;
template <>
inline constexpr Type kTypeOf<int32_t> = Type::i32;
template <>
inline constexpr Type kTypeOf<uint64_t> = Type::u64;
template <>
inline constexpr Type kTypeOf<int64_t> = Type::i64;
template <>
inline constexpr Type kTypeOf<float> = Type::f32;
template <>
inline constexpr Type kTypeOf<double> = Type::f64;
template <>
inline constexpr Type kTypeOf<gstack::cf32> = Type::cf32;
template <>
inline constexpr Type kTypeOf<std::complex<double>> = Type::cf64;

inline constexpr std::array<uint32_t, 256> kCrc32Table = [] {
  std::array<uint32_t, 256> table{};
  for (uint32_t i = 0; i < table.size(); ++i) {
    uint32_t value = i;
    for (int bit = 0; bit < 8; ++bit) {
      value = (value >> 1) ^ ((value & 1) != 0 ? 0xEDB88320U : 0U);
    }
    table[i] = value;
  }
  return table;
}();

inline uint32_t crc32(std::span<const std::byte> data) noexcept {
  uint32_t value = ~0U;
  for (const std::byte b : data) {
    value = (value >> 8) ^ kCrc32Table[(value ^ std::to_integer<uint32_t>(b)) & 0xFF];
  }
  return ~value;
}

struct Header {
  std::array<char, 8> magic;
  uint32_t version, case_count, field_count, string_bytes;
  uint64_t file_bytes;
  uint32_t checksum, description_offset, description_length;
  std::array<uint32_t, 5> reserved;
};
static_assert(sizeof(Header) == 64);

struct CaseEntry {
  uint32_t name_offset, name_length, first_field, field_count;
};
static_assert(sizeof(CaseEntry) == 16);

struct FieldEntry {
  uint32_t name_offset, name_length, type, rank;
  std::array<uint32_t, 4> dims;
  uint64_t data_offset, data_bytes;
};
static_assert(sizeof(FieldEntry) == 48);

template <class T>
T read_at(std::span<const std::byte> data, size_t offset) noexcept {
  T value{};
  std::memcpy(&value, data.data() + offset, sizeof(T));
  return value;
}

}  // namespace detail

class Field {
 public:
  std::string_view name() const noexcept { return name_; }
  Type type() const noexcept { return type_; }
  // Empty for a scalar; the last index runs fastest.
  std::span<const uint32_t> shape() const noexcept { return {dims_.data(), rank_}; }
  size_t size() const noexcept {
    size_t count = 1;
    for (const uint32_t dim : dims_) {
      count *= dim;
    }
    return count;
  }

  // The elements in storage order, 64-byte aligned.
  template <class T>
  std::span<const T> array() const {
    static_assert(detail::kTypeOf<T> != Type{0}, "no field type corresponds to T");
    require(type_ == detail::kTypeOf<T> && rank_ > 0, "is not an array of the requested type");
    return {reinterpret_cast<const T*>(data_.data()), size()};
  }

  int64_t integer() const {
    require(type_ == Type::i64 && rank_ == 0, "is not an integer scalar");
    return detail::read_at<int64_t>(data_, 0);
  }
  double real() const {
    require(type_ == Type::f64 && rank_ == 0, "is not a real scalar");
    return detail::read_at<double>(data_, 0);
  }

  // Bits as stored: first bit in the most significant position, every row on a new byte.
  std::span<const uint8_t> packed_bits() const {
    require(type_ == Type::bit, "is not a bit field");
    return {reinterpret_cast<const uint8_t*>(data_.data()), data_.size()};
  }
  // One byte (0 or 1) per bit, rows without gaps.
  std::vector<uint8_t> unpack_bits() const {
    const std::span<const uint8_t> packed = packed_bits();
    const size_t row_bits = shape().back();
    const size_t row_bytes = (row_bits + 7) / 8;
    std::vector<uint8_t> bits;
    bits.reserve(size());
    for (size_t row = 0; row < packed.size(); row += row_bytes) {
      for (size_t i = 0; i < row_bits; ++i) {
        bits.push_back((packed[row + i / 8] >> (7 - i % 8)) & 1);
      }
    }
    return bits;
  }

 private:
  friend class VectorFile;

  void require(bool condition, const char* problem) const {
    if (!condition) {
      throw std::logic_error("vector field '" + std::string(name_) + "' " + problem);
    }
  }

  std::string_view name_;
  Type type_ = Type::u8;
  uint32_t rank_ = 0;
  std::array<uint32_t, 4> dims_{};
  std::span<const std::byte> data_;
};

class Case {
 public:
  std::string_view name() const noexcept { return name_; }
  std::span<const Field> fields() const noexcept { return fields_; }

  const Field* find(std::string_view name) const noexcept {
    for (const Field& field : fields_) {
      if (field.name() == name) {
        return &field;
      }
    }
    return nullptr;
  }
  const Field& operator[](std::string_view name) const {
    const Field* field = find(name);
    if (field == nullptr) {
      throw std::out_of_range("vector case '" + std::string(name_) + "' has no field '" +
                              std::string(name) + "'");
    }
    return *field;
  }

 private:
  friend class VectorFile;

  std::string_view name_;
  std::vector<Field> fields_;
};

// Owns the file image; cases, fields and spans point into it.
class VectorFile {
 public:
  VectorFile(VectorFile&&) noexcept = default;
  VectorFile& operator=(VectorFile&&) noexcept = default;
  VectorFile(const VectorFile&) = delete;
  VectorFile& operator=(const VectorFile&) = delete;
  ~VectorFile() = default;

  // name is relative to tests/vectors.
  static VectorFile open(const std::string& name) {
    Result<VectorFile> file = load(std::string(GSTACK_VECTORS_DIR) + "/" + name);
    if (!file) {
      throw std::runtime_error(file.error().message);
    }
    return std::move(file).value();
  }

  static Result<VectorFile> load(const std::string& path) {
    // A directory opens as a stream and reports a huge size.
    std::error_code status;
    if (!std::filesystem::is_regular_file(path, status)) {
      return Error{Errc::io_error, path + ": not a regular file"};
    }
    std::ifstream stream(path, std::ios::binary | std::ios::ate);
    const std::streamoff size = stream ? static_cast<std::streamoff>(stream.tellg()) : -1;
    if (size < 0) {
      return Error{Errc::io_error, path + ": cannot open"};
    }
    AlignedVector<std::byte> image(static_cast<size_t>(size));
    stream.seekg(0);
    stream.read(reinterpret_cast<char*>(image.data()), size);
    if (!stream) {
      return Error{Errc::io_error, path + ": cannot read"};
    }
    Result<VectorFile> file = parse(std::move(image));
    if (!file) {
      return Error{file.error().code, path + ": " + file.error().message};
    }
    return file;
  }

  static Result<VectorFile> parse(AlignedVector<std::byte> image) {
    VectorFile file(std::move(image));
    if (const char* problem = file.index(); problem != nullptr) {
      return Error{Errc::parse_error, problem};
    }
    return file;
  }

  std::string_view description() const noexcept { return description_; }
  std::span<const Case> cases() const noexcept { return cases_; }
  const Case& operator[](std::string_view name) const {
    for (const Case& candidate : cases_) {
      if (candidate.name() == name) {
        return candidate;
      }
    }
    throw std::out_of_range("no vector case '" + std::string(name) + "'");
  }

 private:
  explicit VectorFile(AlignedVector<std::byte> image) : image_(std::move(image)) {}

  // Returns the first problem or nullptr.
  const char* index() {
    using detail::CaseEntry;
    using detail::FieldEntry;
    using detail::Header;
    const std::span<const std::byte> data(image_);
    if (data.size() < sizeof(Header)) {
      return "shorter than the header";
    }
    const auto header = detail::read_at<Header>(data, 0);
    if (std::memcmp(header.magic.data(), "GSTKVEC", 8) != 0) {
      return "not a vector file";
    }
    if (header.version != 1) {
      return "unsupported version";
    }
    if (header.file_bytes != data.size()) {
      return "size differs from the header";
    }
    if (detail::crc32(data.subspan(sizeof(Header))) != header.checksum) {
      return "checksum mismatch";
    }
    // 32-bit counts times small entry sizes cannot overflow 64 bits.
    const uint64_t fields_at = sizeof(Header) + uint64_t{header.case_count} * sizeof(CaseEntry);
    const uint64_t strings_at = fields_at + uint64_t{header.field_count} * sizeof(FieldEntry);
    if (strings_at + header.string_bytes > data.size()) {
      return "tables exceed the file";
    }
    strings_ = {reinterpret_cast<const char*>(data.data()) + strings_at, header.string_bytes};

    if (!string_at(header.description_offset, header.description_length, description_)) {
      return "description outside the string table";
    }
    cases_.resize(header.case_count);
    for (size_t i = 0; i < cases_.size(); ++i) {
      const auto entry = detail::read_at<CaseEntry>(data, sizeof(Header) + i * sizeof(CaseEntry));
      if (!string_at(entry.name_offset, entry.name_length, cases_[i].name_)) {
        return "case name outside the string table";
      }
      if (uint64_t{entry.first_field} + entry.field_count > header.field_count) {
        return "case fields outside the field table";
      }
      cases_[i].fields_.resize(entry.field_count);
      for (size_t j = 0; j < entry.field_count; ++j) {
        const size_t at = fields_at + (entry.first_field + j) * sizeof(FieldEntry);
        const char* problem =
            read_field(detail::read_at<FieldEntry>(data, at), cases_[i].fields_[j]);
        if (problem != nullptr) {
          return problem;
        }
      }
    }
    return nullptr;
  }

  const char* read_field(const detail::FieldEntry& entry, Field& field) const {
    if (!string_at(entry.name_offset, entry.name_length, field.name_)) {
      return "field name outside the string table";
    }
    if (entry.type == 0 || entry.type >= detail::kTypeSize.size()) {
      return "unknown field type";
    }
    field.type_ = Type{entry.type};
    if (entry.rank > entry.dims.size() || (entry.rank == 0 && field.type_ == Type::bit)) {
      return "invalid rank";
    }
    // Sizes stay below the file size after every step, so the products cannot overflow.
    const uint64_t limit = image_.size();
    uint64_t bytes = detail::kTypeSize[entry.type];
    for (size_t i = entry.dims.size(); i-- > 0;) {
      const uint64_t dim = entry.dims[i];
      if (dim == 0 || (i >= entry.rank && dim != 1)) {
        return "invalid dimension";
      }
      if (field.type_ == Type::bit && i == entry.rank - 1) {
        bytes = (dim + 7) / 8;
      } else {
        bytes *= dim;
      }
      if (bytes > limit) {
        return "field larger than the file";
      }
    }
    if (bytes != entry.data_bytes) {
      return "field size does not match its shape";
    }
    const uint64_t alignment = entry.rank == 0 ? 8 : kCacheLine;
    if (entry.data_offset > limit || limit - entry.data_offset < bytes ||
        entry.data_offset % alignment != 0) {
      return "field data misplaced";
    }
    field.rank_ = entry.rank;
    field.dims_ = entry.dims;
    field.data_ = std::span<const std::byte>(image_).subspan(entry.data_offset, bytes);
    return nullptr;
  }

  bool string_at(uint32_t offset, uint32_t length, std::string_view& out) const noexcept {
    if (uint64_t{offset} + length > strings_.size()) {
      return false;
    }
    out = strings_.substr(offset, length);
    return true;
  }

  AlignedVector<std::byte> image_;
  std::string_view strings_, description_;
  std::vector<Case> cases_;
};

}  // namespace gstack::vectors
