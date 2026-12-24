gstack_add_test(common_log_test DEPS gstack_common gstack_crypto Threads::Threads
  REQUIRES fmt::fmt SOURCES log_test.cpp)
if(NOT CMAKE_CROSSCOMPILING)  # qemu has no seccomp
  target_sources(common_log_test PRIVATE system_call_test.cpp)
endif()

# The YAML sections of log, metrics and trace, and the configuration in force.
gstack_add_test(common_log_config_test DEPS gstack_common
  REQUIRES yaml-cpp::yaml-cpp fmt::fmt SOURCES config_log_test.cpp)

# See tests/common/buffer/CMakeLists.txt for the settings of the memory model.
set(model_sources ${PROJECT_SOURCE_DIR}/tests/common/buffer/weak_memory.cpp ring_end_test.cpp)
gstack_add_test(common_log_model_test DEPS gstack_common SOURCES ${model_sources})
set_property(TEST common_log_model_test APPEND PROPERTY
  ENVIRONMENT "ASAN_OPTIONS=detect_stack_use_after_return=0:strict_string_checks=1")
if(GSTACK_SANITIZE MATCHES "thread")
  set_source_files_properties(${model_sources} PROPERTIES COMPILE_OPTIONS -fno-sanitize=thread)
endif()

gstack_add_bench(common_log_bench DEPS gstack_common Threads::Threads REQUIRES fmt::fmt)

# What must not compile, and what the cell binary must not contain. The same for every build type.
if(NOT CMAKE_CROSSCOMPILING AND NOT GSTACK_SANITIZE)
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  add_test(NAME log_compile_test
    COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/log_compile_test.py
            ${CMAKE_CXX_COMPILER} ${PROJECT_SOURCE_DIR}/src)
  set_tests_properties(log_compile_test PROPERTIES LABELS unit TIMEOUT 300)
endif()
