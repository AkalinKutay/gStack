gstack_add_test(common_buffer_test DEPS gstack_common Threads::Threads TIMEOUT 900
  SOURCES spsc_ring_test.cpp notifier_test.cpp pool_test.cpp region_test.cpp system_calls.cpp)
target_link_options(common_buffer_test PRIVATE
  LINKER:--wrap=syscall,--wrap=mmap,--wrap=munmap,--wrap=mlock,--wrap=madvise)

gstack_add_test(common_fd_notifier_test DEPS gstack_common Threads::Threads
  SOURCES fd_notifier_test.cpp)
target_link_options(common_fd_notifier_test PRIVATE LINKER:--wrap=eventfd_write)

# The explorer abandons the stack frames of a replay at every step. TSan and ASan's use-after-return
# check would keep a record for each of them and run out of memory. Nothing is lost: the explorer has
# a single thread, and all other ASan and UBSan checks stay on.
set(model_sources weak_memory.cpp weak_memory_test.cpp protocol_test.cpp fd_protocol_test.cpp)
gstack_add_test(common_buffer_model_test DEPS gstack_common SOURCES ${model_sources})
set_property(TEST common_buffer_model_test APPEND PROPERTY
  ENVIRONMENT "ASAN_OPTIONS=detect_stack_use_after_return=0:strict_string_checks=1")
if(GSTACK_SANITIZE MATCHES "thread")
  set_source_files_properties(${model_sources} PROPERTIES COMPILE_OPTIONS -fno-sanitize=thread)
endif()

gstack_add_bench(common_buffer_bench DEPS gstack_common Threads::Threads)
