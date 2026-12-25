gstack_add_test(phy_channel_estimator_test
  SOURCES kernels_test.cpp filters_test.cpp vectors_test.cpp channel_estimator_test.cpp
  DEPS gstack_phy SIMD)
gstack_add_test(phy_channel_estimator_loss_test
  SOURCES loss_test.cpp
  DEPS gstack_phy SHARDS 4 TIMEOUT 1200)
gstack_add_test(phy_channel_estimator_fading_test
  SOURCES fading_test.cpp
  DEPS gstack_phy gstack_radio_loopback TIMEOUT 1200)
gstack_add_bench(phy_channel_estimator_bench DEPS gstack_phy)
