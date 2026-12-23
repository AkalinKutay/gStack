#pragma once

// Number of times a thread of this process entered an RtScope; nullptr without rt_guard.
extern "C" [[gnu::weak]] unsigned long gstack_rt_guard_scopes() noexcept;
