gstack_add_test(phy_pusch_test
  SOURCES uci_layout_test.cpp grant_test.cpp harq_test.cpp vectors_test.cpp uci_test.cpp
  DEPS gstack_phy SIMD)
gstack_add_test(phy_pusch_statistics_test SOURCES uci_statistics_test.cpp dtx_test.cpp
  DEPS gstack_phy SHARDS 2 TIMEOUT 1200)
gstack_add_test(phy_pusch_link_test SOURCES link_test.cpp DEPS gstack_phy TIMEOUT 1200)
gstack_add_bench(phy_pusch_bench DEPS gstack_phy)

# Takes minutes and is started by hand.
add_executable(phy_pusch_scan pusch_scan.cpp)
target_include_directories(phy_pusch_scan PRIVATE ${PROJECT_SOURCE_DIR})
target_link_libraries(phy_pusch_scan PRIVATE gstack_options gstack_phy)
