# With GSTACK_ONLY: ran/pdcp;fuzz/pdcp;common/buffer;common/crypto;common/metrics;common/rt;
# common/rt_guard;common/time
file(GLOB tests CONFIGURE_DEPENDS *_test.cpp)
gstack_add_test(ran_pdcp_test DEPS gstack_ran_pdcp
  SOURCES ${tests} support.cpp ${PROJECT_SOURCE_DIR}/tests/common/crypto/standard_vectors.cpp
  SHARDS 7)  # for the time with TSan
gstack_add_bench(ran_pdcp_bench DEPS gstack_ran_pdcp SOURCES pdcp_bench.cpp support.cpp)
# Own directory: cross builds have no OpenSSL and skip it.
add_subdirectory(openssl)
