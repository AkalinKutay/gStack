// A key must be gone from the memory of the process as soon as nothing needs it any more: neither
// the entities nor the stack may hold it. The test reads all writable memory through the kernel.

#include <fcntl.h>
#include <gtest/gtest.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <thread>
#include <vector>

#include "common/crypto/secret.h"
#include "tests/ran/pdcp/support.h"

namespace gstack::ran::test {
namespace {

// The test keeps only the complement of its keys.
using Hidden = std::array<uint8_t, 16>;

Hidden hidden_key(uint8_t seed) {
  Hidden key{};
  for (uint32_t i = 0; i < key.size(); ++i) {
    key[i] = static_cast<uint8_t>(~(uint32_t{seed} * 29 + i * i * 13 + 101));
  }
  return key;
}

// How often the key is in memory. Finds it as the first round key of AES and as the key of SNOW 3G.
size_t count_copies(const Hidden& hidden) {
  const auto octet = [&](size_t i) { return static_cast<uint8_t>(~hidden[i]); };
  std::FILE* const maps = std::fopen("/proc/self/maps", "r");
  const int memory = open("/proc/self/mem", O_RDONLY | O_CLOEXEC);
  EXPECT_TRUE(maps != nullptr && memory >= 0);
  static std::vector<uint8_t> chunk(size_t{1} << 20);
  const auto chunk_begin = reinterpret_cast<uintptr_t>(chunk.data());
  size_t found = 0;
  std::array<char, 512> line{};
  while (std::fgets(line.data(), line.size(), maps) != nullptr) {
    unsigned long begin = 0, end = 0;
    std::array<char, 5> flags{};
    if (std::sscanf(line.data(), "%lx-%lx %4s", &begin, &end, flags.data()) != 3 ||
        flags[0] != 'r' || flags[1] != 'w' ||
        end - begin > (1UL << 32)) {  // the shadow memory of a sanitizer
      continue;
    }
    // Two chunks have the length of a key in common.
    for (unsigned long at = begin; at < end; at += chunk.size() - hidden.size()) {
      const ssize_t n = pread(memory, chunk.data(), std::min<size_t>(chunk.size(), end - at),
                              static_cast<off_t>(at));
      if (n < static_cast<ssize_t>(hidden.size())) {
        break;
      }
      const uint8_t* const last = chunk.data() + n - hidden.size();
      for (const uint8_t* here = chunk.data(); here <= last; ++here) {
        here = static_cast<const uint8_t*>(
            std::memchr(here, octet(0), static_cast<size_t>(last - here) + 1));
        if (here == nullptr) {
          break;
        }
        size_t same = 1;
        while (same < hidden.size() && here[same] == octet(same)) {
          ++same;
        }
        const uintptr_t address = at + static_cast<uintptr_t>(here - chunk.data());
        const bool own = address >= chunk_begin && address < chunk_begin + chunk.size();
        if (same == hidden.size() && !own) {
          ++found;
        }
      }
    }
  }
  std::fclose(maps);
  close(memory);
  crypto::secure_zero(chunk.data(), chunk.size());
  return found;
}

// Searches in a thread of its own. The frames of a search in the thread that has used the keys
// would overwrite what is left on its stack, more or less of it on different machines.
class Search {
 public:
  Search() = default;
  Search(const Search&) = delete;
  Search& operator=(const Search&) = delete;
  ~Search() {
    state_ = State::End;
    thread_.join();
  }

  size_t copies_of(const Hidden& hidden) {
    hidden_ = hidden;
    state_ = State::Asked;
    while (state_ != State::Answered) {
      std::this_thread::yield();
    }
    return found_;
  }

 private:
  enum class State : uint8_t { Idle, Asked, Answered, End };

  void run() {
    while (state_ != State::End) {
      if (state_ == State::Asked) {
        found_ = count_copies(hidden_);
        state_ = State::Answered;
      }
      std::this_thread::yield();
    }
  }

  std::atomic<State> state_{State::Idle};
  Hidden hidden_{};
  size_t found_ = 0;
  std::thread thread_{[this] { run(); }};
};

// Calls f with the keys, which exist only for that time.
template <class F>
void with_keys(uint8_t seed, NeaId nea, NiaId nia, F f) {
  SecurityConfig config{};
  config.nea = nea;
  config.nia = nia;
  config.cipher = config.integrity = true;
  const Hidden enc = hidden_key(seed), integrity = hidden_key(static_cast<uint8_t>(seed + 100));
  for (size_t i = 0; i < 16; ++i) {
    config.k_enc[i] = static_cast<uint8_t>(~enc[i]);
    config.k_int[i] = static_cast<uint8_t>(~integrity[i]);
  }
  f(config);
  crypto::secure_zero(&config, sizeof(config));
}
struct Algorithms {
  NeaId nea;
  NiaId nia;
};

class PdcpWipe : public testing::TestWithParam<Algorithms> {
 protected:
  size_t copies_of(uint8_t seed) {
    return search_.copies_of(hidden_key(seed)) +
           search_.copies_of(hidden_key(static_cast<uint8_t>(seed + 100)));
  }

  Pool small_{2304, 64}, large_{9344, 2};

 private:
  Search search_;
};

TEST_P(PdcpWipe, ADrbForgetsItsKeys) {
  const auto [nea, nia] = GetParam();
  auto ring = std::make_unique<DlSduRing>();
  Sink sink;
  const auto factory = make_drb_pdcp_factory(
      PdcpSide::Gnb, {.out = *ring, .packets = *small_, .large_packets = *large_},
      {.drbs = 2, .tx_sdus = 32});
  const auto bearer = [](uint16_t epoch) {
    return BearerId{.ue = kUe, .lcid = drb_lcid(1), .epoch = epoch};
  };
  DrbPdcp drb{};
  with_keys(1, nea, nia, [&](const SecurityConfig& keys) {
    drb = factory->open(bearer(1), am_config(), keys, sink);
  });
  EXPECT_GE(copies_of(1), 2U) << "the search does not find what must be there";
  for (uint32_t i = 0; i < 6; ++i) {
    drb.tx->on_sdu(small_.buffer(bytes_of(i, 100), 16), 0);
  }
  const auto pump = [&](uint32_t budget) {
    drb.tx->pump(budget);
    for (RlcSdu sdu{}; ring->try_pop(sdu);) {
      BufferPtr::adopt(sdu.sdu);
    }
  };
  pump(UINT32_MAX);
  drb.rx->on_sdu(
      {.bearer = bearer(1), .sdu = small_.buffer(Bytes(60, 0x80)).release(), .barrier = false});
  EXPECT_EQ(sink.failures.size(), 1U);

  with_keys(2, nea, nia, [&](const SecurityConfig& keys) {
    drb.tx->reestablish(2, keys);
    drb.rx->reestablish(2, keys);
  });
  drb.rx->on_sdu({.bearer = bearer(2), .sdu = {}, .barrier = true});
  drb.tx->on_status({.type = RlcStatus::Type::Barrier, .bearer = bearer(2), .value = 0});
  pump(200);
  EXPECT_GE(copies_of(1), 1U);  // some SDUs still have the old key
  pump(UINT32_MAX);
  EXPECT_EQ(copies_of(1), 0U);
  EXPECT_GE(copies_of(2), 2U);

  // With nothing on the way the barrier itself is the end of the old keys.
  drb.tx->on_status({.type = RlcStatus::Type::Delivered, .bearer = bearer(2), .value = 5});
  with_keys(3, nea, nia, [&](const SecurityConfig& keys) {
    drb.tx->reestablish(3, keys);
    drb.rx->reestablish(3, keys);
  });
  EXPECT_GE(copies_of(2), 2U);
  drb.tx->on_status({.type = RlcStatus::Type::Barrier, .bearer = bearer(3), .value = 0});
  drb.rx->on_sdu({.bearer = bearer(3), .sdu = {}, .barrier = true});
  EXPECT_EQ(copies_of(2), 0U);

  with_keys(4, nea, nia, [&](const SecurityConfig& keys) {
    drb.tx->reestablish(4, keys);
    drb.rx->reestablish(4, keys);
  });
  EXPECT_GE(copies_of(4), 2U);
  factory->close(drb);  // with a command that waits for its barrier
  EXPECT_EQ(copies_of(3), 0U);
  EXPECT_EQ(copies_of(4), 0U);
}

TEST_P(PdcpWipe, AnSrbForgetsItsKeys) {
  class NoSink final : public ISrbSink {
   public:
    void on_srb_sdu(UeKey, Lcid, const BufferView&) override {}
    void on_srb_integrity_failure(UeKey, Lcid) override {}
    void on_srb_stuck(UeKey, Lcid) override {}
  } sink;
  const auto [nea, nia] = GetParam();
  auto ring = std::make_unique<DlSrbRing>();
  const auto factory = make_srb_pdcp_factory(PdcpSide::Gnb, *ring, *small_, *large_);
  auto srb = factory->create({.ue = kUe, .lcid = 1, .epoch = 1}, sink);
  const auto send = [&] {
    srb->send(small_.buffer(bytes_of(1, 50), 16));
    RlcSdu sdu{};
    ASSERT_TRUE(ring->try_pop(sdu));
    BufferPtr::adopt(sdu.sdu);
  };
  with_keys(11, nea, nia, [&](const SecurityConfig& keys) {
    srb->set_tx_security(keys);
    srb->set_rx_security(keys);
  });
  EXPECT_GE(copies_of(11), 2U);
  send();
  with_keys(12, nea, nia, [&](const SecurityConfig& keys) { srb->reestablish(2, keys, true); });
  srb->on_sdu({.bearer = {.ue = kUe, .lcid = 1, .epoch = 2}, .sdu = {}, .barrier = true});
  send();
  EXPECT_EQ(copies_of(11), 0U);
  with_keys(13, nea, nia, [&](const SecurityConfig& keys) { srb->reestablish(3, keys, true); });
  with_keys(14, nea, nia, [&](const SecurityConfig& keys) { srb->reestablish(4, keys, false); });
  EXPECT_EQ(copies_of(12), 0U);
  EXPECT_EQ(copies_of(13), 0U);
  EXPECT_GE(copies_of(14), 2U);
  srb.reset();
  EXPECT_EQ(copies_of(14), 0U);
}

INSTANTIATE_TEST_SUITE_P(Algorithms, PdcpWipe,
                         testing::Values(Algorithms{NeaId::Nea1, NiaId::Nia1},
                                         Algorithms{NeaId::Nea2, NiaId::Nia2}));

}  // namespace
}  // namespace gstack::ran::test
