// K_gNB and the keys below it stay in memory only as long as the UE is there, and once: neither the
// request of the AMF nor a command nor the stack keeps another copy. The test reads all writable
// memory of the process through the kernel.

#include <fcntl.h>
#include <gtest/gtest.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <vector>

#include "common/crypto/secret.h"
#include "tests/ran/rrc_ue/network.h"

namespace gstack::ran::rrc::test {
namespace {

// The test keeps only the complement of what it looks for.
using Hidden = std::array<uint8_t, 16>;

template <class Key>
Hidden hide(const Key& key) {  // the first half
  Hidden hidden{};
  for (size_t i = 0; i < hidden.size(); ++i) hidden[i] = static_cast<uint8_t>(~key[i]);
  return hidden;
}

struct Region {
  unsigned long begin, end;
};
std::vector<Region> writable_regions() {
  std::vector<Region> regions;
  std::FILE* const maps = std::fopen("/proc/self/maps", "r");
  std::array<char, 512> line{};
  while (maps != nullptr && std::fgets(line.data(), line.size(), maps) != nullptr) {
    Region region{};
    std::array<char, 5> flags{};
    if (std::sscanf(line.data(), "%lx-%lx %4s", &region.begin, &region.end, flags.data()) == 3 &&
        flags[0] == 'r' && flags[1] == 'w' &&
        region.end - region.begin <= (1UL << 32)) {  // more: the shadow memory of a sanitizer
      regions.push_back(region);
    }
  }
  if (maps != nullptr) std::fclose(maps);
  return regions;
}

size_t copies_of(const Hidden& hidden) {
  const auto octet = [&](size_t i) { return static_cast<uint8_t>(~hidden[i]); };
  const int memory = open("/proc/self/mem", O_RDONLY | O_CLOEXEC);
  EXPECT_GE(memory, 0);
  static std::vector<uint8_t> chunk(size_t{1} << 20);
  const auto chunk_begin = reinterpret_cast<uintptr_t>(chunk.data());
  size_t found = 0;
  for (const Region& region : writable_regions()) {
    // Two chunks have the length of a key in common.
    for (unsigned long at = region.begin; at < region.end; at += chunk.size() - hidden.size()) {
      const ssize_t n = pread(memory, chunk.data(), std::min<size_t>(chunk.size(), region.end - at),
                              static_cast<off_t>(at));
      if (n < static_cast<ssize_t>(hidden.size())) break;
      const uint8_t* const last = chunk.data() + n - hidden.size();
      for (const uint8_t* here = chunk.data(); here <= last; ++here) {
        here = static_cast<const uint8_t*>(
            std::memchr(here, octet(0), static_cast<size_t>(last - here) + 1));
        if (here == nullptr) break;
        size_t same = 1;
        while (same < hidden.size() && here[same] == octet(same)) ++same;
        const uintptr_t address = at + static_cast<uintptr_t>(here - chunk.data());
        const bool own = address >= chunk_begin && address < chunk_begin + chunk.size();
        if (same == hidden.size() && !own) ++found;
      }
    }
  }
  close(memory);
  crypto::secure_zero(chunk.data(), chunk.size());
  return found;
}

struct Secrets {
  Hidden k_gnb, rrc_enc, rrc_int, up_enc, up_int;
};

// The AMF hands over a key that exists nowhere else.
[[gnu::noinline]] Secrets give_key(Rrc& rrc, UeKey ue) {
  NgapToRrc message{ue, ContextSetupRequest{}};
  auto& request = std::get<ContextSetupRequest>(message.msg);
  request.security = {.nea_mask = 0x4000, .nia_mask = 0x4000};
  for (size_t i = 0; i < request.k_gnb.size(); ++i) {
    request.k_gnb[i] = static_cast<uint8_t>(i * i * 7 + 91 * i + 57);
  }
  AsKeys keys = as_keys(request.k_gnb, 2, 2);
  const Secrets secrets{.k_gnb = hide(request.k_gnb),
                        .rrc_enc = hide(keys.rrc_enc),
                        .rrc_int = hide(keys.rrc_int),
                        .up_enc = hide(keys.up_enc),
                        .up_int = hide(keys.up_int)};
  rrc.on_ngap(message);
  crypto::secure_zero(request.k_gnb.data(), request.k_gnb.size());
  crypto::secure_zero(&keys, sizeof(keys));
  return secrets;
}

// What a re-establishment makes of the key of the UE. Worked out in another process, so that
// nothing of it stays in the memory of this one.
Secrets keys_after_change(const Network& net, const TestUe& ue) {
  std::array<int, 2> ends{};
  EXPECT_EQ(pipe(ends.data()), 0);
  const pid_t child = fork();
  if (child == 0) {
    const KeyOctets k_gnb =
        horizontal_key(ue.k_gnb, net.cell.phy.phys_cell_id, net.cell.phy.ssb_arfcn);
    const AsKeys keys = as_keys(k_gnb, 2, 2);
    const Secrets secrets{.k_gnb = hide(k_gnb),
                          .rrc_enc = hide(keys.rrc_enc),
                          .rrc_int = hide(keys.rrc_int),
                          .up_enc = hide(keys.up_enc),
                          .up_int = hide(keys.up_int)};
    _exit(write(ends[1], &secrets, sizeof(secrets)) == sizeof(secrets) ? 0 : 1);
  }
  Secrets secrets{};
  EXPECT_EQ(read(ends[0], &secrets, sizeof(secrets)), static_cast<ssize_t>(sizeof(secrets)));
  int status = 0;
  EXPECT_TRUE(waitpid(child, &status, 0) == child && status == 0);
  for (const int end : ends) close(end);
  return secrets;
}

// The key goes to ran-up in one place of the ring, and no command stays behind on the stack.
TEST(Keys, OfADrbAreOnlyInTheCommand) {
  Network net;
  net.start();
  TestUe& ue = net.add_ue();
  // Of this test only: the UEs of the others have left copies in the free memory.
  for (size_t i = 0; i < ue.k_gnb.size(); ++i) ue.k_gnb[i] = static_cast<uint8_t>(i * i * 11 + 83);
  net.secure(ue);
  net.set_up_session(ue, 1, {Network::flow(9, 9)});
  ASSERT_TRUE(ue.nea == 2 && ue.nia == 2);
  const Secrets next = keys_after_change(net, ue);
  ASSERT_EQ(copies_of(next.up_int), 0U) << "the test itself is clean";
  ue.deaf = true;  // it would work out the keys as well
  ue.reestablish();
  net.run_cp();  // ran-up has not read the ReestablishDrb yet
  ASSERT_EQ(net.state(ue), UeState::ReestablishWait);
  EXPECT_EQ(copies_of(next.k_gnb), 1U);
  EXPECT_EQ(copies_of(next.up_enc), 1U);
  EXPECT_EQ(copies_of(next.up_int), 1U);
}

TEST(Keys, AreInMemoryOnceAndThenGone) {
  Network net;
  net.start();
  TestUe& ue = net.add_ue();
  ue.connect();
  net.run();
  ue.deaf = true;  // it would work out the keys as well
  // Straight to RRC: the fake of NGAP keeps what it hands over.
  const Secrets secrets = give_key(*net.rrc, ue.key);
  net.run();
  ASSERT_EQ(net.state(ue), UeState::SecurityPending);
  EXPECT_EQ(copies_of(secrets.k_gnb), 1U);
  EXPECT_EQ(copies_of(secrets.up_enc), 0U) << "there is no DRB yet";
  EXPECT_EQ(copies_of(secrets.up_int), 0U);
  net.rrc->on_ngap({kNoUe, ResetUes{true, {}, {}}});
  net.pass(1150);  // the RRCRelease waits a second for the answer to the SecurityModeCommand
  ASSERT_TRUE(net.empty());
  for (const Hidden& secret : {secrets.k_gnb, secrets.rrc_enc, secrets.rrc_int}) {
    EXPECT_EQ(copies_of(secret), 0U);
  }
}

}  // namespace
}  // namespace gstack::ran::rrc::test
