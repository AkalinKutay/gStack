gstack_add_test(core_udm_store_test
  DEPS gstack_core_udm_store
  REQUIRES SQLite::SQLite3 OpenSSL::Crypto
  SOURCES sealed_value_test.cpp key_file_test.cpp home_key_test.cpp schema_test.cpp store_test.cpp
          durability_test.cpp write_lock_test.cpp faulty_vfs.cpp support.cpp)
if(TARGET core_udm_store_test)
  target_compile_definitions(core_udm_store_test PRIVATE
    GSTACK_SCHEMA_FILE="${PROJECT_SOURCE_DIR}/src/core/udm/schema.sql")
endif()

gstack_add_test(subscriber_tool_test
  DEPS gstack_core_udm_store
  REQUIRES SQLite::SQLite3 OpenSSL::Crypto
  SOURCES tool_test.cpp support.cpp)
if(TARGET subscriber_tool_test)
  add_dependencies(subscriber_tool_test gstack-subscriber)
  target_compile_definitions(subscriber_tool_test PRIVATE
    GSTACK_SUBSCRIBER_TOOL="$<TARGET_FILE:gstack-subscriber>")
endif()

gstack_add_bench(core_udm_store_bench
  DEPS gstack_core_udm_store
  REQUIRES SQLite::SQLite3 OpenSSL::Crypto
  SOURCES store_bench.cpp support.cpp)
