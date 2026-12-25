gstack_add_test(phy_ldpc_decoder_test
  SOURCES kernels_test.cpp row_order_test.cpp decoder_test.cpp cost_model_test.cpp
  core_speed_test.cpp
  DEPS gstack_phy SIMD TIMEOUT 600)
gstack_add_test(phy_ldpc_backend_test SOURCES backend_test.cpp plan_test.cpp
  DEPS gstack_phy TIMEOUT 600)
gstack_add_test(phy_ldpc_loss_test SOURCES loss_test.cpp DEPS gstack_phy SHARDS 4 TIMEOUT 1200)
gstack_add_bench(phy_ldpc_decoder_bench DEPS gstack_phy)

# The tables of phy.md 5.3; started by hand, as the programs of tests/bench/ldpc.
if(TARGET gstack_bench_ldpc)
  add_executable(ldpc_decoder_tables decoder_tables.cpp)
  target_link_libraries(ldpc_decoder_tables PRIVATE gstack_bench_ldpc)
endif()
