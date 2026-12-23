# The only place for x86-64 flags and the kernel suffix -> flag mapping (platform.md 5).
set(GSTACK_ARCH_FLAGS_x86_64 -march=x86-64-v3 -mtune=alderlake)

set(GSTACK_ARCH_SUFFIXES_x86_64 avx2 vnni gfni aesni vaes vpclmul)
set(GSTACK_SUFFIX_FLAGS_avx2)
set(GSTACK_SUFFIX_FLAGS_vnni -mavxvnni)
set(GSTACK_SUFFIX_FLAGS_gfni -mgfni)
# NIA1 multiplies in GF(2^64) with PCLMULQDQ next to AES-NI (ran-protocols.md 4.4).
set(GSTACK_SUFFIX_FLAGS_aesni -maes -mpclmul)
set(GSTACK_SUFFIX_FLAGS_vaes -maes -mvaes)
set(GSTACK_SUFFIX_FLAGS_vpclmul -mpclmul -mvpclmulqdq)
