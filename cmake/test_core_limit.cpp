// A death test ends with SIGABRT, and the kernel then starts the program of a "|" core_pattern
// (apport on Ubuntu), which takes 0.1 s to seconds. A core limit of 0 does not prevent that:
// core(5), "Piping core dumps to a program". A limit of 1 byte does, see do_coredump() in the
// kernel's fs/coredump.c, and is too small for a core file.
#include <sys/resource.h>

namespace {

// Before the constructors of all other files: they may abort too.
[[gnu::constructor(101)]] void limit_core() {
  rlimit limit{};
  getrlimit(RLIMIT_CORE, &limit);
  limit.rlim_cur = 1;
  setrlimit(RLIMIT_CORE, &limit);
}

}  // namespace
