gstack_add_test(phy_prach_kernels_test SOURCES prach_kernels_test.cpp prach_tables_test.cpp
  DEPS gstack_phy SIMD)
gstack_add_test(phy_prach_test SOURCES prach_detector_test.cpp
  DEPS gstack_phy REQUIRES FFTW3f::fftw3f SIMD)
gstack_add_test(phy_prach_performance_test SOURCES prach_performance_test.cpp
  DEPS gstack_phy REQUIRES FFTW3f::fftw3f SHARDS 4 TIMEOUT 1200)
gstack_add_bench(phy_prach_bench DEPS gstack_phy REQUIRES FFTW3f::fftw3f)
