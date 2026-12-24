gstack_add_test(phy_polar_test
  SOURCES encoder_test.cpp polar_scl_test.cpp short_block_test.cpp
  DEPS gstack_phy SIMD)
gstack_add_test(phy_polar_bler_test SOURCES polar_bler_test.cpp DEPS gstack_phy TIMEOUT 1200)
