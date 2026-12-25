# The UL of CpuL1 (docs/phy.md 5.4, 6.1, 6.4). The rows of docs/phy.md 8.2 are in tests/phy/backend;
# from there come the cells, the vectors and the signals.
gstack_add_test(phy_processor_ul_test
  SOURCES uplink_rig.cpp decoding_test.cpp intake_test.cpp records_test.cpp schedule_test.cpp
          threads_test.cpp
  DEPS phy_backend_l1_suite REQUIRES FFTW3f::fftw3f SHARDS 4 TIMEOUT 900)
if(TARGET phy_processor_ul_test)
  target_compile_definitions(phy_processor_ul_test PRIVATE
    GSTACK_CONFIGS_DIR="${PROJECT_SOURCE_DIR}/configs")
endif()

# Two UL slots in virtual time, some 20 000 times.
gstack_add_test(phy_processor_ul_scan_test
  SOURCES virtual_decoder.cpp plan_scan_test.cpp
  DEPS phy_backend_l1_suite REQUIRES FFTW3f::fftw3f SHARDS 8 TIMEOUT 900)

gstack_add_bench(phy_processor_ul_bench
  SOURCES uplink_rig.cpp ul_slot_bench.cpp
  DEPS phy_backend_l1_suite REQUIRES FFTW3f::fftw3f)
