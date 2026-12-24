gstack_add_test(phy_ofdm_kernels_test SOURCES kernels_test.cpp tables_test.cpp DEPS gstack_phy SIMD)
gstack_add_test(phy_ofdm_fft_test SOURCES fft_test.cpp
  DEPS gstack_phy Threads::Threads REQUIRES FFTW3f::fftw3f)
gstack_add_test(phy_ofdm_test SOURCES modulator_test.cpp demodulator_test.cpp
  DEPS gstack_phy REQUIRES FFTW3f::fftw3f SIMD)
gstack_add_bench(phy_ofdm_bench DEPS gstack_phy REQUIRES FFTW3f::fftw3f)
