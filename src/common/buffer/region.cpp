#include "common/buffer/region.h"

#include <linux/mman.h>
#include <sys/mman.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <limits>
#include <string>
#include <system_error>
#include <utility>

namespace gstack {
namespace {

constexpr size_t kHugePage = size_t{2} << 20;

std::string describe(int error) { return std::generic_category().message(error); }

// Before the log module exists stderr is the only sink; create() runs during start-up only.
void warn(const char* what, size_t bytes, int error) {
  std::fprintf(stderr, "warn: memory region of %zu bytes: %s: %s\n", bytes, what,
               describe(error).c_str());
}

std::byte* map(size_t bytes, int extra_flags) noexcept {
  void* const p = mmap(nullptr, bytes, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS | extra_flags, -1, 0);
  return p == MAP_FAILED ? nullptr : static_cast<std::byte*>(p);
}

// 4 KB pages at a 2 MB boundary: the kernel merges only aligned ranges into huge pages.
std::byte* map_for_merging(size_t bytes) noexcept {
  std::byte* const p = map(bytes + kHugePage, 0);
  if (p == nullptr) {
    return nullptr;
  }
  const size_t head = (kHugePage - reinterpret_cast<uintptr_t>(p) % kHugePage) % kHugePage;
  if (head != 0) {
    munmap(p, head);
  }
  if (head != kHugePage) {
    munmap(p + head + bytes, kHugePage - head);
  }
  madvise(p + head, bytes, MADV_HUGEPAGE);  // a hint; without it the 4 KB pages stay
  return p + head;
}

}  // namespace

Result<MappedRegion> MappedRegion::create(size_t bytes, PageSize page_size) {
  const auto small_page = static_cast<size_t>(sysconf(_SC_PAGESIZE));
  const size_t page = page_size == PageSize::k2M ? kHugePage : small_page;
  if (bytes == 0 || bytes > std::numeric_limits<size_t>::max() - 2 * kHugePage) {
    return Error{Errc::invalid_argument, "memory region: invalid size " + std::to_string(bytes)};
  }
  bytes = (bytes + page - 1) / page * page;

  std::byte* p = nullptr;
  if (page_size == PageSize::k2M) {
    p = map(bytes, MAP_HUGETLB | MAP_HUGE_2MB);
    if (p == nullptr) {
      warn("no 2 MB pages, using 4 KB pages", bytes, errno);
      p = map_for_merging(bytes);
    }
  } else {
    p = map(bytes, 0);
  }
  if (p == nullptr) {
    return Error{Errc::no_memory,
                 "memory region of " + std::to_string(bytes) + " bytes: " + describe(errno)};
  }
  MappedRegion region({p, bytes});

  // Touched even if mlock succeeds: a page is then writable, not a shared copy of the zero page.
  for (size_t i = 0; i < bytes; i += small_page) {
    *static_cast<volatile std::byte*>(p + i) = std::byte{0};
  }
  if (mlock(p, bytes) != 0) {
    warn("not locked", bytes, errno);
  }
  return region;
}

MappedRegion::MappedRegion(MappedRegion&& other) noexcept
    : bytes_(std::exchange(other.bytes_, {})) {}

MappedRegion& MappedRegion::operator=(MappedRegion&& other) noexcept {
  MappedRegion incoming(std::move(other));
  std::swap(bytes_, incoming.bytes_);  // the old mapping ends here, not with `other`
  return *this;
}

MappedRegion::~MappedRegion() {
  if (!bytes_.empty()) {
    munmap(bytes_.data(), bytes_.size());
  }
}

}  // namespace gstack
