#pragma once

#include <fcntl.h>
#include <gtest/gtest.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <span>
#include <thread>
#include <vector>

namespace gstack::test {

// Tells whether a secret has stayed anywhere in the memory of the process: heap, freed memory,
// stacks, globals. Reads all that is writable through the kernel. The object itself has only the
// complement.
class HiddenSecret {
 public:
  static constexpr size_t kSize = 32;

  explicit HiddenSecret(uint8_t seed) {
    for (uint32_t i = 0; i < kSize; ++i) {
      hidden_[i] = static_cast<uint8_t>(~(uint32_t{seed} * 29 + i * i * 13 + i * 7 + 101));
    }
    searcher_ = std::thread([this] { work(); });
  }
  HiddenSecret(const HiddenSecret&) = delete;
  HiddenSecret& operator=(const HiddenSecret&) = delete;
  ~HiddenSecret() {
    tell(State::End);
    searcher_.join();
  }

  // Writes the secret over the first octets; the caller has to wipe them.
  void reveal(std::span<uint8_t> out) const {
    for (size_t i = 0; i < kSize; ++i) out[i] = octet(i);
  }
  static void wipe(std::span<uint8_t> octets) { ::explicit_bzero(octets.data(), octets.size()); }

  // How often one of its halves is there: two for a whole copy. Halves, because free() writes over
  // the first octets of what it gets. Another thread searches, and this one only waits: calls would
  // write over the frames that have just ended, where a copy may be.
  size_t traces() const {
    tell(State::Search);
    while (state_ != State::Found) std::this_thread::yield();
    return found_;
  }

 private:
  enum class State : uint8_t { Idle, Search, Found, End };

  void tell(State state) const {
    state_ = state;
    state_.notify_one();
  }
  void work() const {
    for (State state = state_; state != State::End; state = state_) {
      if (state == State::Search) {
        found_ = search();
        state_ = State::Found;
      } else {
        state_.wait(state);
      }
    }
  }

  size_t search() const {
    static std::vector<uint8_t> chunk(size_t{1} << 20);
    const int memory = ::open("/proc/self/mem", O_RDONLY | O_CLOEXEC);
    EXPECT_GE(memory, 0);
    const auto chunk_begin = reinterpret_cast<uintptr_t>(chunk.data());
    size_t found = 0;
    for (const Region& region : writable_regions()) {
      // The chunks overlap, so that every half is in just one of them as a whole.
      for (uintptr_t at = region.begin; at < region.end; at += chunk.size() - (kHalf - 1)) {
        const size_t wanted = std::min<size_t>(chunk.size(), region.end - at);
        const ssize_t size = ::pread(memory, chunk.data(), wanted, static_cast<off_t>(at));
        if (size < static_cast<ssize_t>(kHalf)) break;
        for (const size_t half : {size_t{0}, kHalf}) {
          for (const size_t offset : places({chunk.data(), static_cast<size_t>(size)}, half)) {
            const uintptr_t address = at + offset;
            const bool own = address >= chunk_begin && address < chunk_begin + chunk.size();
            if (!own) ++found;  // not what the search itself has read
          }
        }
      }
    }
    ::close(memory);
    wipe(chunk);
    return found;
  }

  static constexpr size_t kHalf = kSize / 2;
  struct Region {
    uintptr_t begin, end;
  };

  uint8_t octet(size_t i) const { return static_cast<uint8_t>(~hidden_[i]); }

  std::vector<size_t> places(std::span<const uint8_t> in, size_t half) const {
    std::vector<size_t> found;
    const uint8_t* const last = in.data() + in.size() - kHalf;
    for (const uint8_t* here = in.data(); here <= last; ++here) {
      const auto left = static_cast<size_t>(last - here) + 1;
      here = static_cast<const uint8_t*>(std::memchr(here, octet(half), left));
      if (here == nullptr) break;
      size_t same = 1;
      while (same < kHalf && here[same] == octet(half + same)) ++same;
      if (same == kHalf) found.push_back(static_cast<size_t>(here - in.data()));
    }
    return found;
  }

  static std::vector<Region> writable_regions() {
    constexpr uintptr_t kLargest = uintptr_t{1} << 32;  // more: the shadow memory of a sanitizer
    std::vector<Region> regions;
    std::FILE* const maps = std::fopen("/proc/self/maps", "r");
    EXPECT_NE(maps, nullptr);
    std::array<char, 512> line{};
    while (maps != nullptr && std::fgets(line.data(), line.size(), maps) != nullptr) {
      unsigned long begin = 0, end = 0;
      std::array<char, 5> flags{};
      if (std::sscanf(line.data(), "%lx-%lx %4s", &begin, &end, flags.data()) == 3 &&
          flags[0] == 'r' && flags[1] == 'w' && end - begin <= kLargest) {
        regions.push_back({begin, end});
      }
    }
    if (maps != nullptr) std::fclose(maps);
    return regions;
  }

  std::array<uint8_t, kSize> hidden_{};
  mutable std::atomic<State> state_{State::Idle};
  mutable size_t found_ = 0;
  std::thread searcher_;
};

}  // namespace gstack::test
