gstack_add_test(phy_modulation_test
  SOURCES mapper_test.cpp demapper_test.cpp
  DEPS gstack_phy SIMD)
gstack_add_test(phy_modulation_loss_test
  SOURCES demapper_loss_test.cpp
  DEPS gstack_phy TIMEOUT 1200)
gstack_add_bench(phy_modulation_bench DEPS gstack_phy)
