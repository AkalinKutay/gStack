gstack_add_test(radio_channel_test DEPS gstack_radio_loopback Threads::Threads SIMD
  SOURCES channel_test.cpp)
gstack_add_test(radio_loopback_test DEPS gstack_radio gstack_radio_loopback Threads::Threads
  SOURCES hub_test.cpp radio_test.cpp)

gstack_add_test(radio_config_test DEPS gstack_radio_loopback REQUIRES yaml-cpp::yaml-cpp
  SOURCES config_test.cpp)
if(TARGET radio_config_test)
  target_compile_definitions(radio_config_test PRIVATE
    GSTACK_CONFIGS_DIR="${PROJECT_SOURCE_DIR}/configs")
endif()

gstack_add_bench(radio_loopback_bench DEPS gstack_radio_loopback)

find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME radio_loopback_reference
  COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/reference.py
          --check ${CMAKE_CURRENT_SOURCE_DIR}/channel_test.cpp)
set_tests_properties(radio_loopback_reference PROPERTIES LABELS unit TIMEOUT 300)
