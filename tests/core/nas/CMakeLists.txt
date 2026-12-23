gstack_add_test(core_nas_test DEPS gstack_core_nas)
if(TARGET core_nas_test)
  target_compile_definitions(core_nas_test PRIVATE
    GSTACK_NAS_TEST_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
endif()
add_subdirectory(tshark)
