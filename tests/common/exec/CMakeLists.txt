gstack_add_test(common_exec_test DEPS gstack_common Threads::Threads TIMEOUT 900
  SOURCES task_test.cpp executor_test.cpp assignment_test.cpp timeline_test.cpp
          worker_pool_test.cpp)

# The explorer of tests/common/buffer runs the queues of the pool under the weak memory model.
set(model_sources ${PROJECT_SOURCE_DIR}/tests/common/buffer/weak_memory.cpp protocol_test.cpp)
gstack_add_test(common_exec_model_test DEPS gstack_common TIMEOUT 900 SOURCES ${model_sources})
# It abandons the stack frames of a replay at every step; see tests/common/buffer/CMakeLists.txt.
set_property(TEST common_exec_model_test APPEND PROPERTY
  ENVIRONMENT "ASAN_OPTIONS=detect_stack_use_after_return=0:strict_string_checks=1")
if(GSTACK_SANITIZE MATCHES "thread")
  set_source_files_properties(${model_sources} PROPERTIES COMPILE_OPTIONS -fno-sanitize=thread)
endif()

gstack_add_bench(common_exec_bench DEPS gstack_common Threads::Threads)
