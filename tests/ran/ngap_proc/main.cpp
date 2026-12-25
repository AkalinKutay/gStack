// The program runs itself again inside "unshare -Urn": a network of its own, no privilege needed.

#include <gtest/gtest.h>
#include <unistd.h>

#include <array>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "tests/ran/ngap_proc/support.h"

int main(int argc, char** argv) {
  constexpr const char* kInside = "GSTACK_NGAP_TEST_INSIDE";
  // NOLINTNEXTLINE(concurrency-mt-unsafe): there is one thread
  if (std::getenv(kInside) == nullptr) {
    std::array<char, PATH_MAX> self{};
    if (readlink("/proc/self/exe", self.data(), self.size() - 1) < 0) return 1;
    setenv(kInside, "1", 1);  // NOLINT(concurrency-mt-unsafe)
    std::vector<const char*> command{"unshare", "-Urn", "--", self.data()};
    command.insert(command.end(), argv + 1, argv + argc);
    command.push_back(nullptr);
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast): execvp does not change its arguments
    execvp("unshare", const_cast<char* const*>(command.data()));
    std::perror("unshare");
    return 1;
  }
  testing::InitGoogleTest(&argc, argv);
  gstack::ran::ngap::test::set_loopback(true);
  return RUN_ALL_TESTS();
}
