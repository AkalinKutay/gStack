#include "tests/common/asn1/vectors.h"

#include <gtest/gtest.h>

#include <thread>

namespace gstack::asn1::test {
namespace {

Result<Octets> recode(const Vector& vector) {
  Octets out(16384);
  const auto size = vector.codec->recode(vector.octets, out);
  if (!size) return size.error();
  out.resize(size.value());
  return out;
}

// Every length below `size`; of a long message a sample and the last ones, because each length
// costs a complete run.
std::vector<size_t> shorter_lengths(size_t size) {
  constexpr size_t kEvery = 512;
  constexpr size_t kLast = 8;
  constexpr size_t kStep = 97;
  std::vector<size_t> lengths;
  for (size_t length = 0; length < size; ++length) {
    if (size <= kEvery || length + kLast >= size || length % kStep == 0) lengths.push_back(length);
  }
  return lengths;
}

TEST(Asn1Vectors, RecodingReproducesPycrateOctets) {
  const auto vectors = read_vectors("messages.txt");
  EXPECT_EQ(vectors.size(), 34U);
  for (const Vector& vector : vectors) {
    const auto octets = recode(vector);
    ASSERT_TRUE(octets) << vector.name << ": " << octets.error().message;
    EXPECT_EQ(octets.value(), vector.octets) << vector.name;
  }
}

TEST(Asn1Vectors, KnownMessagesReportNothing) {
  for (const Vector& vector : read_vectors("messages.txt")) {
    UnknownValues unknown = {{&vector, "left over"}};
    EXPECT_TRUE(vector.codec->decode(vector.octets, unknown)) << vector.name;
    EXPECT_TRUE(unknown.empty()) << vector.name;
    EXPECT_TRUE(vector.codec->decode_known(vector.octets)) << vector.name;
  }
}

TEST(Asn1Vectors, RejectionFollowsTheReport) {
  int rejected = 0;
  for (const Vector& vector : read_vectors("later_release.txt")) {
    UnknownValues unknown;
    if (!vector.codec->decode(vector.octets, unknown)) continue;
    const auto known = vector.codec->decode_known(vector.octets);
    EXPECT_EQ(static_cast<bool>(known), unknown.empty()) << vector.name;
    if (known) continue;
    ++rejected;
    EXPECT_EQ(known.error().code, Errc::parse_error) << vector.name;
    EXPECT_NE(known.error().message.find("unknown value of"), std::string::npos)
        << known.error().message;
  }
  // The event, the names, the numbers, the algorithms and the cause.
  EXPECT_EQ(rejected, 5);
}

TEST(Asn1Vectors, EveryShorterInputIsRejected) {
  UnknownValues unknown;
  for (const Vector& vector : read_vectors("messages.txt")) {
    const std::span<const uint8_t> octets = vector.octets;
    for (const size_t size : shorter_lengths(octets.size())) {
      const auto result = vector.codec->decode(octets.first(size), unknown);
      ASSERT_FALSE(result) << vector.name << ", " << size << " octets";
      EXPECT_EQ(result.error().code, Errc::parse_error);
    }
  }
}

TEST(Asn1Vectors, OctetsBehindTheMessage) {
  for (const Vector& vector : read_vectors("messages.txt")) {
    Octets octets = vector.octets;
    octets.push_back(0);
    // RRC pads PCCH and BCCH (TS 38.331 V17.18.0 8.5); NGAP has no padding.
    EXPECT_EQ(static_cast<bool>(vector.codec->decode_known(octets)), vector.codec->syntax == "uper")
        << vector.name;
  }
}

TEST(Asn1Vectors, OutputBufferIsNeverExceeded) {
  for (const Vector& vector : read_vectors("messages.txt")) {
    Octets exact(vector.octets.size());
    const auto fits = vector.codec->recode(vector.octets, exact);
    ASSERT_TRUE(fits) << vector.name;
    EXPECT_EQ(fits.value(), exact.size());
    for (const size_t size : shorter_lengths(exact.size())) {
      Octets small(size);
      const auto result = vector.codec->recode(vector.octets, small);
      ASSERT_FALSE(result) << vector.name << ", " << size << " octets";
      EXPECT_EQ(result.error().code, Errc::no_resource);
    }
  }
}

// gNB and core decode NGAP in the same process, on different threads.
TEST(Asn1Vectors, ThreadsDoNotShareState) {
  const auto vectors = read_vectors("messages.txt");
  std::vector<std::thread> threads;
  std::array<int, 4> matches{};
  threads.reserve(matches.size());
  for (int& count : matches) {
    threads.emplace_back([&vectors, &count] {
      for (int round = 0; round < 20; ++round) {
        for (const Vector& vector : vectors) {
          const auto octets = recode(vector);
          if (octets && octets.value() == vector.octets) ++count;
        }
      }
    });
  }
  for (std::thread& thread : threads) thread.join();
  for (const int count : matches) EXPECT_EQ(count, 20 * static_cast<int>(vectors.size()));
}

}  // namespace
}  // namespace gstack::asn1::test
