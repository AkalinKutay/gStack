# DL and control of CpuL1 (docs/phy.md 6.4, 6.5). The rows of docs/phy.md 8.2 are in
# tests/phy/backend; from there come the cells, the vectors and the L2 of the stepped mode.
gstack_add_test(phy_processor_dl_test
  DEPS phy_backend_l1_suite REQUIRES FFTW3f::fftw3f SHARDS 4 TIMEOUT 600)
gstack_add_bench(phy_processor_dl_bench
  SOURCES dl_slot_bench.cpp rig.cpp
  DEPS phy_backend_l1_suite REQUIRES FFTW3f::fftw3f)
