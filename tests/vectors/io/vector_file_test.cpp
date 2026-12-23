#include "tests/vectors/io/vector_file.h"

#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <limits>
#include <numeric>
#include <set>
#include <string>
#include <vector>

namespace gstack::vectors {
namespace {

template <class T>
std::vector<T> copy(const Field& field) {
  const std::span<const T> values = field.array<T>();
  return {values.begin(), values.end()};
}

std::vector<uint32_t> shape(const Field& field) {
  return {field.shape().begin(), field.shape().end()};
}

// The expected values are the literals of tests/reference/common/generate.py.
TEST(VectorFile, ReadsEveryType) {
  const VectorFile file = VectorFile::open("io/format_sample.vec");
  EXPECT_EQ(file.description(), "Format sample: \xC2\xB5");
  ASSERT_EQ(file.cases().size(), 3U);

  const Case& integers = file["integers"];
  EXPECT_EQ(integers["scalar"].integer(), -5);
  EXPECT_TRUE(integers["scalar"].shape().empty());
  EXPECT_EQ(copy<uint8_t>(integers["u8"]), (std::vector<uint8_t>{0, 1, 255}));
  EXPECT_EQ(copy<int8_t>(integers["i8"]), (std::vector<int8_t>{-128, 0, 127}));
  EXPECT_EQ(shape(integers["u16"]), (std::vector<uint32_t>{2, 3}));
  EXPECT_EQ(copy<uint16_t>(integers["u16"]), (std::vector<uint16_t>{1, 2, 3, 4, 5, 65535}));
  EXPECT_EQ(copy<int16_t>(integers["i16"]), (std::vector<int16_t>{-32768, 32767}));
  EXPECT_EQ(copy<uint32_t>(integers["u32"]), (std::vector<uint32_t>{4294967295U}));
  EXPECT_EQ(copy<int32_t>(integers["i32"]),
            (std::vector<int32_t>{std::numeric_limits<int32_t>::min(), 2147483647}));
  EXPECT_EQ(copy<uint64_t>(integers["u64"]),
            (std::vector<uint64_t>{std::numeric_limits<uint64_t>::max(), 1}));
  EXPECT_EQ(copy<int64_t>(integers["i64"]),
            (std::vector<int64_t>{std::numeric_limits<int64_t>::min(),
                                  std::numeric_limits<int64_t>::max()}));

  const Case& reals = file["reals"];
  EXPECT_EQ(reals["scalar"].real(), 0.1);
  EXPECT_EQ(copy<float>(reals["f32"]), (std::vector<float>{1.5F, -0.25F}));
  EXPECT_EQ(copy<double>(reals["f64"]), (std::vector<double>{0.1, -1e300}));
  EXPECT_EQ(shape(reals["cf32"]), (std::vector<uint32_t>{1, 2, 1}));
  EXPECT_EQ(copy<cf32>(reals["cf32"]), (std::vector<cf32>{{1.0F, 2.0F}, {-3.0F, 0.5F}}));
  EXPECT_EQ(copy<std::complex<double>>(reals["cf64"]),
            (std::vector<std::complex<double>>{{0.1, -0.2}}));

  const Case& bits = file["bits"];
  EXPECT_EQ(bits["one"].unpack_bits(), (std::vector<uint8_t>{1}));
  EXPECT_EQ(bits["nine"].size(), 9U);
  EXPECT_EQ(bits["nine"].unpack_bits(), (std::vector<uint8_t>{1, 0, 1, 1, 0, 0, 0, 0, 1}));
  const std::span<const uint8_t> packed = bits["nine"].packed_bits();
  EXPECT_EQ(std::vector<uint8_t>(packed.begin(), packed.end()), (std::vector<uint8_t>{0xB0, 0x80}));
  EXPECT_EQ(shape(bits["rows"]), (std::vector<uint32_t>{2, 3}));
  EXPECT_EQ(bits["rows"].packed_bits().size(), 2U);
  EXPECT_EQ(bits["rows"].unpack_bits(), (std::vector<uint8_t>{1, 1, 1, 0, 0, 1}));
}

TEST(VectorFile, WrongAccessThrows) {
  const VectorFile file = VectorFile::open("io/format_sample.vec");
  EXPECT_THROW(file["absent"], std::out_of_range);
  const Case& integers = file["integers"];
  EXPECT_THROW(integers["absent"], std::out_of_range);
  EXPECT_EQ(integers.find("absent"), nullptr);
  EXPECT_THROW(integers["u8"].array<int8_t>(), std::logic_error);
  EXPECT_THROW(integers["scalar"].array<int64_t>(), std::logic_error);
  EXPECT_THROW(integers["u8"].integer(), std::logic_error);
  EXPECT_THROW(integers["scalar"].real(), std::logic_error);
  EXPECT_THROW(integers["u8"].unpack_bits(), std::logic_error);
  EXPECT_THROW(VectorFile::open("io/absent.vec"), std::runtime_error);
}

TEST(VectorFile, LoadReportsUnreadablePaths) {
  const std::string root(GSTACK_VECTORS_DIR);
  for (const std::string& path : {root, root + "/io", root + "/io/absent.vec", std::string()}) {
    const Result<VectorFile> file = VectorFile::load(path);
    ASSERT_FALSE(file) << path;
    EXPECT_EQ(file.error().code, Errc::io_error) << path;
  }
}

class MalformedFile : public testing::Test {
 protected:
  void SetUp() override {
    const std::string path = std::string(GSTACK_VECTORS_DIR) + "/io/format_sample.vec";
    std::ifstream stream(path, std::ios::binary);
    const std::vector<char> bytes{std::istreambuf_iterator<char>(stream), {}};
    ASSERT_GT(bytes.size(), 64U);
    image_.resize(bytes.size());
    std::memcpy(image_.data(), bytes.data(), bytes.size());
  }

  uint32_t u32_at(size_t offset) const { return detail::read_at<uint32_t>(image_, offset); }

  void put(size_t offset, uint32_t value) {
    std::memcpy(image_.data() + offset, &value, sizeof(value));
  }

  // Seals the changed image so that parsing gets past the checksum.
  std::string error_with_valid_checksum() {
    put(32, detail::crc32(std::span<const std::byte>(image_).subspan(64)));
    return error();
  }

  std::string error() const {
    const Result<VectorFile> file = VectorFile::parse(image_);
    if (file) {
      return "";
    }
    EXPECT_EQ(file.error().code, Errc::parse_error);
    return file.error().message;
  }

  // Offset of a member in the entry of the first field ("scalar") and the second one ("u8").
  size_t field_member(size_t field, size_t member) const {
    return 64 + size_t{16} * u32_at(12) + 48 * field + member;
  }

  AlignedVector<std::byte> image_;
};

TEST_F(MalformedFile, UnchangedImageParses) {
  EXPECT_EQ(error(), "");
  EXPECT_EQ(error_with_valid_checksum(), "");
}

TEST_F(MalformedFile, Header) {
  const AlignedVector<std::byte> original = image_;
  image_.resize(63);
  EXPECT_EQ(error(), "shorter than the header");
  image_ = original;
  image_.pop_back();
  EXPECT_EQ(error(), "size differs from the header");
  image_ = original;
  put(0, 0);
  EXPECT_EQ(error(), "not a vector file");
  image_ = original;
  put(8, 2);
  EXPECT_EQ(error(), "unsupported version");
  image_ = original;
  image_.back() ^= std::byte{1};
  EXPECT_EQ(error(), "checksum mismatch");
  image_ = original;
  put(12, 0xFFFFFFFFU);
  EXPECT_EQ(error(), "tables exceed the file");
  image_ = original;
  put(16, 0xFFFFFFFFU);
  EXPECT_EQ(error(), "tables exceed the file");
  image_ = original;
  put(20, 0xFFFFFFFFU);
  EXPECT_EQ(error(), "tables exceed the file");
  image_ = original;
  put(36, 0xFFFFFFFFU);
  EXPECT_EQ(error(), "description outside the string table");
}

TEST_F(MalformedFile, CaseTable) {
  const AlignedVector<std::byte> original = image_;
  put(64, 0xFFFFFFFFU);
  EXPECT_EQ(error_with_valid_checksum(), "case name outside the string table");
  image_ = original;
  put(64 + 8, 0xFFFFFFFFU);
  EXPECT_EQ(error_with_valid_checksum(), "case fields outside the field table");
  image_ = original;
  put(64 + 12, u32_at(16) + 1);
  EXPECT_EQ(error_with_valid_checksum(), "case fields outside the field table");
}

TEST_F(MalformedFile, FieldTable) {
  struct Change {
    size_t member;
    uint32_t value;
    const char* problem;
  };
  const Change changes[] = {
      {4, 0xFFFFFFFFU, "field name outside the string table"},
      {8, 0, "unknown field type"},
      {8, 14, "unknown field type"},
      {8, 4, "field size does not match its shape"},
      {12, 5, "invalid rank"},
      {12, 0, "invalid dimension"},
      {16, 0, "invalid dimension"},
      {20, 2, "invalid dimension"},
      {16, 4, "field size does not match its shape"},
      {16, 0xFFFFFFFFU, "field larger than the file"},
      {32, u32_at(field_member(1, 32)) + 8, "field data misplaced"},
      {32, 0xFFFFFFC0U, "field data misplaced"},
      {36, 0xFFFFFFFFU, "field data misplaced"},
      {40, 4, "field size does not match its shape"},
  };
  const AlignedVector<std::byte> original = image_;
  for (const Change& change : changes) {
    image_ = original;
    put(field_member(1, change.member), change.value);
    EXPECT_EQ(error_with_valid_checksum(), change.problem) << "member at " << change.member;
  }
  // A scalar bit field has no row to pack.
  image_ = original;
  put(field_member(0, 8), 1);
  EXPECT_EQ(error_with_valid_checksum(), "invalid rank");
}

std::vector<std::string> stored_files() {
  const std::filesystem::path root(GSTACK_VECTORS_DIR);
  std::vector<std::string> names;
  for (const char* directory : {"coding", "sequences", "ofdm"}) {
    for (const auto& entry : std::filesystem::directory_iterator(root / directory)) {
      if (entry.path().extension() == ".vec") {
        names.push_back(std::string(directory) + "/" + entry.path().filename().string());
      }
    }
  }
  return names;
}

TEST(StoredVectors, AreReadable) {
  const std::vector<std::string> names = stored_files();
  EXPECT_EQ(names.size(), 17U);
  for (const std::string& name : names) {
    SCOPED_TRACE(name);
    const VectorFile file = VectorFile::open(name);
    EXPECT_FALSE(file.description().empty());
    ASSERT_FALSE(file.cases().empty());
    std::set<std::string_view> seen;
    for (const Case& c : file.cases()) {
      EXPECT_TRUE(seen.insert(c.name()).second) << c.name();
      ASSERT_FALSE(c.fields().empty()) << c.name();
    }
  }
}

// Long division written from TS 38.212 5.1 on the bits as the file holds them.
TEST(StoredVectors, CrcMatchesLongDivision) {
  const VectorFile file = VectorFile::open("coding/crc.vec");
  for (const Case& c : file.cases()) {
    const auto length = static_cast<uint32_t>(c["crc_length"].integer());
    const auto poly = static_cast<uint32_t>(c["poly"].integer());
    std::vector<uint8_t> dividend = c["bits"].unpack_bits();
    const size_t size = dividend.size();
    dividend.resize(size + length, 0);
    for (size_t i = 0; i < size; ++i) {
      if (dividend[i] != 0) {
        for (uint32_t j = 0; j < length; ++j) {
          dividend[i + 1 + j] ^= static_cast<uint8_t>((poly >> (length - 1 - j)) & 1);
        }
      }
    }
    int64_t remainder = 0;
    for (size_t i = size; i < dividend.size(); ++i) {
      remainder = 2 * remainder + dividend[i];
    }
    EXPECT_EQ(remainder, c["crc"].integer()) << c.name();
  }
}

TEST(StoredVectors, SharedChannelLengthsAgree) {
  const VectorFile file = VectorFile::open("coding/shared_channel.vec");
  for (const Case& c : file.cases()) {
    SCOPED_TRACE(c.name());
    const std::span<const uint32_t> e = c["e"].array<uint32_t>();
    EXPECT_EQ(static_cast<int64_t>(e.size()), c["code_blocks"].integer());
    EXPECT_EQ(std::accumulate(e.begin(), e.end(), int64_t{0}), c["g_bits"].integer());
    EXPECT_EQ(static_cast<int64_t>(c["tb"].size()), c["tb_bits"].integer());
    for (const char* name : {"g_rv0", "g_rv1", "g_rv2", "g_rv3"}) {
      EXPECT_EQ(static_cast<int64_t>(c[name].size()), c["g_bits"].integer());
    }
  }
}

// Parseval with the cyclic prefix removed: ties grid, samples and prefix lengths together.
TEST(StoredVectors, OfdmEnergyAgrees) {
  for (const char* name : {"ofdm/ofdm_20mhz.vec", "ofdm/ofdm_40mhz.vec"}) {
    const VectorFile file = VectorFile::open(name);
    for (const Case& c : file.cases()) {
      SCOPED_TRACE(std::string(name) + " " + std::string(c.name()));
      const std::span<const cf32> grid = c["grid"].array<cf32>();
      const std::span<const cf32> samples = c["samples"].array<cf32>();
      const std::span<const uint16_t> cp = c["cp"].array<uint16_t>();
      const auto fft = static_cast<size_t>(c["fft_size"].integer());
      const size_t subcarriers = c["grid"].shape()[1];
      ASSERT_EQ(c["grid"].shape()[0], cp.size());
      size_t position = 0;
      for (size_t l = 0; l < cp.size(); ++l) {
        position += cp[l];
        ASSERT_LE(position + fft, samples.size());
        double in = 0;
        double out = 0;
        for (const cf32 value : grid.subspan(l * subcarriers, subcarriers)) {
          in += static_cast<double>(std::norm(value));
        }
        for (const cf32 value : samples.subspan(position, fft)) {
          out += static_cast<double>(std::norm(value));
        }
        EXPECT_NEAR(out / static_cast<double>(fft), in, 1e-6 * in) << "symbol " << l;
        position += fft;
      }
      EXPECT_EQ(position, samples.size());
    }
  }
}

}  // namespace
}  // namespace gstack::vectors
