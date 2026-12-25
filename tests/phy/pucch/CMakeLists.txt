gstack_add_test(phy_pucch_test
  SOURCES pucch_kernels_test.cpp pucch_tables_test.cpp pucch_vectors_test.cpp
          pucch_receiver_test.cpp
  DEPS gstack_phy SIMD)
# Simulations of about a minute each, for ctest to run side by side.
foreach(part performance silence crowd)
  gstack_add_test(phy_pucch_${part}_test
    SOURCES pucch_${part}_test.cpp
    DEPS gstack_phy TIMEOUT 1200)
endforeach()
gstack_add_test(phy_pucch_fading_test
  SOURCES pucch_fading_test.cpp
  DEPS gstack_phy gstack_radio_loopback TIMEOUT 1200)
gstack_add_bench(phy_pucch_bench DEPS gstack_phy)
