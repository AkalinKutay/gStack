# The only place for aarch64 flags and the kernel suffix -> flag mapping (platform.md 5).
set(GSTACK_ARCH_FLAGS_aarch64 -march=armv8.2-a -mtune=cortex-a78ae)

set(GSTACK_ARCH_SUFFIXES_aarch64 neon armce)
set(GSTACK_SUFFIX_FLAGS_neon)
set(GSTACK_SUFFIX_FLAGS_armce -march=armv8.2-a+crypto)
