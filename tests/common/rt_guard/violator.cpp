// Allocates on the real-time path; not linked with rt_guard. rt_guard_test runs it with LD_PRELOAD.

#include <cstdio>
#include <cstdlib>

#include "common/rt/guard.h"

int main() {
  void* volatile block = nullptr;
  {
    const gstack::rt::RtScope scope;
    block = std::malloc(1);
  }
  std::free(block);
  std::puts("not caught");
}
