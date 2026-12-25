#pragma once

#include <cstdint>

namespace gstack::test {

// Real threads in virtual time. CLOCK_MONOTONIC stands still while any thread of the program runs;
// once all of them sleep it goes on to the earliest moment at which one of them wants to wake up.
// So no thread is ever late, however long it has to wait for a CPU, and what a test sees does not
// depend on the load of the machine. What happens at the same moment still runs side by side.
//
// The linker sends the calls of clock_gettime(), nanosleep(), syscall(), pthread_create() and
// pthread_join() in the test program through here (--wrap in CMakeLists.txt). Notifier and
// std::atomic wait by syscall(SYS_futex); a thread that sleeps in any other way counts as running
// and stops the time. If all threads sleep and none has a limit, the program ends with a message.
//
// ThreadSanitizer sees no more order between the threads than the kernel gives them: this file is
// not instrumented.
//
// One object at a time, made while the program has a single thread, which outlives all others.
class VirtualClock {
 public:
  VirtualClock() noexcept;
  VirtualClock(const VirtualClock&) = delete;
  VirtualClock& operator=(const VirtualClock&) = delete;
  ~VirtualClock();
};

}  // namespace gstack::test
