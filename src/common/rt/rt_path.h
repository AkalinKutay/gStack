#pragma once

// Marks a function of the real-time path: it may run in a SCHED_FIFO thread, so it is noexcept and
// keeps the rules of platform.md 8.2: no heap, no locks, no blocking, no system calls beyond the
// listed ones. The mark is for the reader and for the review; rt_guard (common/rt/guard.h) checks
// the running program. This header includes nothing, so that every module can use it.
//
//   GSTACK_RT void observe(SampleTime end) noexcept;
#define GSTACK_RT
