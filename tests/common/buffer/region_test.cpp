#include "common/buffer/region.h"

#include <gtest/gtest.h>
#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <utility>
#include <vector>

#include "tests/common/buffer/system_calls.h"

namespace gstack {
namespace {

constexpr size_t kHugePage = size_t{2} << 20;

size_t resident_pages(std::span<std::byte> bytes) {
  const auto page = static_cast<size_t>(sysconf(_SC_PAGESIZE));
  std::vector<unsigned char> state(bytes.size() / page);
  EXPECT_EQ(mincore(bytes.data(), bytes.size(), state.data()), 0);
  return static_cast<size_t>(
      std::count_if(state.begin(), state.end(), [](unsigned char s) { return (s & 1) != 0; }));
}

bool is_mapped(void* address) {
  unsigned char state = 0;
  return mincore(address, 1, &state) == 0;
}

TEST(MappedRegion, IsAlignedZeroedAndResident) {
  const auto page = static_cast<size_t>(sysconf(_SC_PAGESIZE));
  for (const size_t size : {size_t{1}, page, page + 1, size_t{300'000}}) {
    auto region = MappedRegion::create(size, PageSize::k4K);
    ASSERT_TRUE(region) << region.error().message;
    const std::span<std::byte> bytes = region.value().bytes();
    EXPECT_EQ(reinterpret_cast<uintptr_t>(bytes.data()) % page, 0U);
    EXPECT_EQ(bytes.size(), (size + page - 1) / page * page);
    EXPECT_TRUE(
        std::all_of(bytes.begin(), bytes.end(), [](std::byte b) { return b == std::byte{}; }));
    EXPECT_EQ(resident_pages(bytes), bytes.size() / page);
  }
}

// Bytes mapped and not unmapped again.
size_t still_mapped(const std::vector<test::MemoryCall>& calls) {
  size_t bytes = 0;
  for (const test::MemoryCall& call : calls) {
    if (call.kind == test::MemoryCall::Kind::map) {
      bytes += call.bytes;
    } else if (call.kind == test::MemoryCall::Kind::unmap) {
      bytes -= call.bytes;
    }
  }
  return bytes;
}

long count_calls(const std::vector<test::MemoryCall>& calls, test::MemoryCall::Kind kind,
                 std::span<const std::byte> range, int argument) {
  return std::count_if(calls.begin(), calls.end(), [&](const test::MemoryCall& call) {
    return call.kind == kind && call.address == range.data() && call.bytes == range.size() &&
           call.argument == argument;
  });
}

// With the 2 MB pages of the system, if it has any, and without; there also when the kernel returns
// an address that is not aligned.
TEST(MappedRegion, HugePagesKeepAlignmentWhenTheyAreMissing) {
  const auto page = static_cast<size_t>(sysconf(_SC_PAGESIZE));
  for (const test::RecordMemory::System system :
       {test::RecordMemory::System{}, test::RecordMemory::System{.huge_pages = false},
        test::RecordMemory::System{.huge_pages = false, .misaligned = true}}) {
    for (const size_t size : {size_t{1}, kHugePage, kHugePage + 1}) {
      const test::RecordMemory record(system);
      {
        auto region = MappedRegion::create(size, PageSize::k2M);
        ASSERT_TRUE(region) << region.error().message;
        const std::span<std::byte> bytes = region.value().bytes();
        EXPECT_EQ(reinterpret_cast<uintptr_t>(bytes.data()) % kHugePage, 0U);
        EXPECT_EQ(bytes.size(), (size + kHugePage - 1) / kHugePage * kHugePage);
        EXPECT_EQ(resident_pages(bytes), bytes.size() / page);
        bytes.front() = std::byte{1};
        bytes.back() = std::byte{2};
        EXPECT_EQ(still_mapped(record.calls), bytes.size()) << "the padding must be unmapped";
        if (!system.huge_pages) {
          EXPECT_EQ(count_calls(record.calls, test::MemoryCall::Kind::advise, bytes, MADV_HUGEPAGE),
                    1);
        }
      }
      EXPECT_EQ(still_mapped(record.calls), 0U);
    }
  }
}

TEST(MappedRegion, IsLocked) {
  for (const PageSize page_size : {PageSize::k4K, PageSize::k2M}) {
    const test::RecordMemory record({});
    auto region = MappedRegion::create(100'000, page_size);
    ASSERT_TRUE(region);
    EXPECT_EQ(count_calls(record.calls, test::MemoryCall::Kind::lock, region.value().bytes(), 0),
              1);
  }
}

// mlock would load the pages itself; a region that cannot be locked must still be in memory.
TEST(MappedRegion, IsResidentWithoutLock) {
  const auto page = static_cast<size_t>(sysconf(_SC_PAGESIZE));
  const test::RecordMemory record({.lock = false});
  auto region = MappedRegion::create(64 * page, PageSize::k4K);
  ASSERT_TRUE(region);
  EXPECT_EQ(resident_pages(region.value().bytes()), 64U);
}

TEST(MappedRegion, RejectsImpossibleSizes) {
  const auto empty = MappedRegion::create(0, PageSize::k4K);
  ASSERT_FALSE(empty);
  EXPECT_EQ(empty.error().code, Errc::invalid_argument);
  const auto overflow = MappedRegion::create(std::numeric_limits<size_t>::max(), PageSize::k2M);
  ASSERT_FALSE(overflow);
  EXPECT_EQ(overflow.error().code, Errc::invalid_argument);
  const auto too_large = MappedRegion::create(size_t{1} << 60, PageSize::k4K);
  ASSERT_FALSE(too_large);
  EXPECT_EQ(too_large.error().code, Errc::no_memory);
}

TEST(MappedRegion, UnmapsExactlyOnce) {
  std::byte* first = nullptr;
  std::byte* second = nullptr;
  {
    auto a = MappedRegion::create(100'000, PageSize::k4K);
    auto b = MappedRegion::create(100'000, PageSize::k4K);
    ASSERT_TRUE(a);
    ASSERT_TRUE(b);
    first = a.value().bytes().data();
    second = b.value().bytes().data();
    MappedRegion moved(std::move(a.value()));
    EXPECT_EQ(moved.bytes().data(), first);
    EXPECT_TRUE(is_mapped(first));
    moved = std::move(b.value());
    EXPECT_EQ(moved.bytes().data(), second);
    EXPECT_FALSE(is_mapped(first)) << "assignment must release the old mapping";
    EXPECT_TRUE(is_mapped(second));
  }
  EXPECT_FALSE(is_mapped(second));
}

}  // namespace
}  // namespace gstack
